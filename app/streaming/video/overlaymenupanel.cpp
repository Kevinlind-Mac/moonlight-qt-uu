#include "overlaymenupanel.h"
#include "uifont.h"
#include "streaming/input/mousemodestatus.h"

#include <QScreen>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QFontMetrics>
#include <QLocale>
#include <QPainterPath>
#include <QtMath>
#include <algorithm>
#include <memory>

namespace {
constexpr qint64 PointerGracePeriodMs = 300;
constexpr int PointerCheckIntervalMs = 150;
constexpr int kQuickBarHeight = 64;
constexpr int kQualityBarHeight = 38;

bool isChineseLocale()
{
    return QLocale().language() == QLocale::Chinese ||
           QLocale::system().name().startsWith(QStringLiteral("zh"));
}

QString uiText(const char* zhText, const QString& fallbackEn)
{
    return isChineseLocale() ? QString::fromUtf8(zhText) : fallbackEn;
}

struct QualityChipSpec
{
    const char* zhName;
    const char* enName;
    int width;
    int height;
    int fps;
    int bitrateKbps;
};

constexpr QualityChipSpec kQualityChips[5] = {
    { "省流", "Eco",   1280,  720,  60,   8000 },
    { "高清", "1080P", 1920, 1080,  60,  20000 },
    { "超清", "2K",    2560, 1440,  60,  45000 },
    { "蓝光", "4K",    3840, 2160,  60,  85000 },
    { "原画", "Ultra", 3840, 2160, 144, 150000 },
};

// UU远程风格深色圆角毛玻璃色板
const QColor MenuSurface("#161A23");
const QColor MenuCardBg("#1E2430");
const QColor MenuHover("#252D3D");
const QColor MenuLine("#2E3748");
const QColor MenuText("#F1F5F9");
const QColor MenuDim("#94A3B8");
const QColor MenuFaint("#64748B");
const QColor MenuAccent("#2DD4BF");
const QColor MenuAccentSoft(45, 212, 191, 38);
const QColor MenuDanger("#FB7185");

// Piecewise-linear bitrate scale. Values are Kbps.
constexpr int kBitrateMinKbps = 500;
constexpr int kBitrateMaxKbps = 800000;
struct BitrateSegment
{
    int maxKbps;
    int stepKbps;
};
constexpr BitrateSegment kBitrateSegments[] = {
    { 5000, 500 },      // 0.5–5 Mbps: 0.5 Mbps
    { 20000, 1000 },    // 5–20 Mbps: 1 Mbps
    { 50000, 2000 },    // 20–50 Mbps: 2 Mbps
    { 100000, 5000 },   // 50–100 Mbps: 5 Mbps
    { 200000, 10000 },  // 100–200 Mbps: 10 Mbps
    { 400000, 50000 },  // 200–400 Mbps: 50 Mbps
    { 800000, 100000 }, // 400–800 Mbps: 100 Mbps
};

constexpr int bitrateSliderMaximum()
{
    int position = 0;
    int segmentMinKbps = kBitrateMinKbps;
    for (const auto& segment : kBitrateSegments) {
        position += (segment.maxKbps - segmentMinKbps) / segment.stepKbps;
        segmentMinKbps = segment.maxKbps;
    }
    return position;
}
constexpr int kBitrateSliderMax = bitrateSliderMaximum();

double bitrateToSliderPosition(int bitrateKbps)
{
    const int bitrate = qBound(kBitrateMinKbps, bitrateKbps, kBitrateMaxKbps);
    double position = 0;
    int segmentMinKbps = kBitrateMinKbps;
    for (const auto& segment : kBitrateSegments) {
        if (bitrate <= segment.maxKbps) {
            return position + (bitrate - segmentMinKbps) / double(segment.stepKbps);
        }
        position += (segment.maxKbps - segmentMinKbps) / double(segment.stepKbps);
        segmentMinKbps = segment.maxKbps;
    }
    return position;
}

int sliderPositionToBitrate(double sliderPosition)
{
    const int position = qBound(0, qRound(sliderPosition), kBitrateSliderMax);
    int segmentStart = 0;
    int segmentMinKbps = kBitrateMinKbps;
    for (const auto& segment : kBitrateSegments) {
        const int segmentSteps = (segment.maxKbps - segmentMinKbps) / segment.stepKbps;
        if (position <= segmentStart + segmentSteps) {
            return segmentMinKbps + (position - segmentStart) * segment.stepKbps;
        }
        segmentStart += segmentSteps;
        segmentMinKbps = segment.maxKbps;
    }
    return kBitrateMaxKbps;
}
// Idle window after the last scrub tick before the change is committed.
constexpr int kBitrateCommitDelayMs = 450;
// Bottom hint bar height, shown only while a gamepad is connected
constexpr int kGamepadHintBarHeight = 30;
}

OverlayMenuPanel::OverlayMenuPanel(QWindow* parent, OverlayWindowMode windowMode)
    : OverlayRasterWindow(parent, windowMode), m_CurrentLevel(0), m_HoveredIndex(-1),
      m_Visible(false), m_HasGamepads(false), m_GamepadUiStyle(GamepadUiStyleXbox),
      m_SwapFaceButtons(false), m_FileMappingState(FileMappingState::Unknown),
      m_FileMappingDetail(tr("Checking")), m_RemoteUsbAvailable(false),
      m_RemoteUsbState(RemoteUsbState::Unavailable), m_RemoteUsbDetail(tr("Unavailable")),
      m_ParentX(0), m_ParentY(0), m_ParentW(0), m_ParentH(0), m_WindowMode(windowMode),
      m_CloseWhenPointerOutside(false), m_ContentOffset(0), m_Closing(false), m_TargetPosition(),
      m_AnchorMode(AnchorMode::RightEdge), m_TriggerPosition(std::nullopt)
{
    Q_ASSERT(m_WindowMode != OverlayWindowMode::WaylandSubsurface || parent != nullptr);
    setFlags(OverlayWindowPolicy::flags(m_WindowMode));

    QSurfaceFormat fmt;
    fmt.setAlphaBufferSize(8);
    setFormat(fmt);

    // Logical (unscaled) values — Qt 6 handles DPI automatically
    m_ItemHeight   = 35;
    m_Padding      = 6;
    m_MenuWidth    = 364;
    m_ShadowMargin = 10;
    m_TitleHeight  = 36;
    m_IconAreaWidth = 28;

    m_LabelFont.setFamilies(UiFont::familyChain(QStringLiteral("Manrope")));
    m_LabelFont.setPointSize(10);
    m_LabelFont.setWeight(QFont::DemiBold);

    m_DetailFont.setFamilies(UiFont::familyChain(QStringLiteral("DM Mono")));
    m_DetailFont.setPointSize(8);

    m_TitleFont = m_DetailFont;
    m_TitleFont.setPointSize(9);
    m_TitleFont.setWeight(QFont::DemiBold);
    m_TitleFont.setLetterSpacing(QFont::AbsoluteSpacing, 1.5);

    // Reuse the same bundled Fluent 24 Regular assets as settings/toolbars.
    // Keep QIcon instances alive so Qt can cache rasterizations for each DPI.
    for (const QString& name : { QStringLiteral("tb-settings"), QStringLiteral("menu-position"),
                                 QStringLiteral("menu-bitrate"), QStringLiteral("menu-files"),
                                 QStringLiteral("cat-peripherals"), QStringLiteral("cat-input"),
                                 QStringLiteral("cat-display"), QStringLiteral("cat-audio"),
                                 QStringLiteral("cat-ui"), QStringLiteral("cat-host"),
                                 QStringLiteral("menu-microphone"),
                                 QStringLiteral("cat-gamepad"), QStringLiteral("menu-close"),
                                 QStringLiteral("menu-next"), QStringLiteral("tb-back") }) {
        m_MenuIcons.insert(name, QIcon(QStringLiteral(":/res/fluent/%1.svg").arg(name)));
    }

    // --- Animations ---
    m_OpacityAnim = new QPropertyAnimation(this, "opacity", this);
    m_SlideAnim   = new QPropertyAnimation(this, "x", this);

    m_ContentSlideAnim = new QVariantAnimation(this);
    m_ContentSlideAnim->setDuration(150);
    m_ContentSlideAnim->setEasingCurve(QEasingCurve::OutQuad);
    connect(m_ContentSlideAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& val) {
        m_ContentOffset = val.toReal();
        forceRepaint();
    });
    connect(m_ContentSlideAnim, &QVariantAnimation::finished, this, [this]() {
        m_ContentOffset = 0;
        forceRepaint();
    });

    m_LeaveTimer.setSingleShot(true);
    connect(&m_LeaveTimer, &QTimer::timeout, this, [this]() {
        if (!m_Visible || !m_CloseWhenPointerOutside) {
            return;
        }

        // A Wayland child surface has reliable enter/leave events but no
        // compositor-wide cursor position. Re-entry cancels this timer in
        // event(), so an outstanding timeout means the pointer stayed out.
        if (OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)) {
            closeMenu();
            return;
        }

        const QRect contentGeometry = geometry().adjusted(
                m_ShadowMargin, m_ShadowMargin,
                -m_ShadowMargin, -m_ShadowMargin);
        if (!contentGeometry.contains(QCursor::pos())) {
            closeMenu();
        }
        else {
            schedulePointerOutsideCheck();
        }
    });

    m_BitrateCommitTimer.setSingleShot(true);
    connect(&m_BitrateCommitTimer, &QTimer::timeout, this, [this]() {
        commitBitrateNow();
    });

    buildMenuLevels();
}

OverlayMenuPanel::~OverlayMenuPanel()
{
}

// ---------------------------------------------------------------------------
// Synchronous repaint — requestUpdate() is async on Windows and may delay
// the visual update by up to 1 second (until the next SDL event arrives).
// This method directly delivers an UpdateRequest event so the paintEvent()
// runs immediately within the current call frame.
// ---------------------------------------------------------------------------

void OverlayMenuPanel::forceRepaint()
{
    if (isExposed()) {
        // Mark entire window as dirty (sets the dirty region for QPaintDeviceWindow)
        update(QRect(0, 0, width(), height()));
        // Synchronously deliver UpdateRequest to trigger paintEvent + backing store flush
        QEvent ev(QEvent::UpdateRequest);
        QCoreApplication::sendEvent(this, &ev);
    }
}

// ---------------------------------------------------------------------------
// Menu structure
// ---------------------------------------------------------------------------

int OverlayMenuPanel::itemsTopOffset() const
{
    if (m_CurrentLevel == 0) {
        return m_TitleHeight + kQuickBarHeight + kQualityBarHeight + m_Padding;
    }
    return m_TitleHeight + m_Padding;
}

QRect OverlayMenuPanel::quickTileRect(int tileIdx, int contentWidth) const
{
    const int padX = 12;
    const int gap = 5;
    const int totalW = contentWidth - padX * 2;
    const int tileW = (totalW - gap * 4) / 5;
    const int tileX = padX + tileIdx * (tileW + gap);
    const int tileY = m_TitleHeight + 6;
    return QRect(tileX, tileY, tileW, kQuickBarHeight - 10);
}

QRect OverlayMenuPanel::qualityChipRect(int chipIdx, int contentWidth) const
{
    const int padX = 12;
    const int gap = 5;
    const int totalW = contentWidth - padX * 2;
    const int chipW = (totalW - gap * 4) / 5;
    const int chipX = padX + chipIdx * (chipW + gap);
    const int chipY = m_TitleHeight + kQuickBarHeight + 4;
    return QRect(chipX, chipY, chipW, kQualityBarHeight - 10);
}

int OverlayMenuPanel::activeQualityChipIndex() const
{
    for (int i = 0; i < 5; ++i) {
        if (m_StreamWidth == kQualityChips[i].width &&
            m_StreamHeight == kQualityChips[i].height) {
            if (kQualityChips[i].width == 3840) {
                if (i == 4 && m_StreamFps >= 100) return 4;
                if (i == 3 && m_StreamFps < 100) return 3;
            } else {
                return i;
            }
        }
    }
    return -1;
}

void OverlayMenuPanel::triggerQuickTile(int tileIdx)
{
    switch (tileIdx) {
    case 0: // 退回窗口 / 进入全屏
        closeMenu();
        if (m_ActionCallback) {
            m_ActionCallback(m_IsFullscreen
                             ? MenuAction::ExitFullScreenToWindowed
                             : MenuAction::ToggleFullScreen);
        }
        break;
    case 1: // 小窗置顶
        m_AlwaysOnTop = !m_AlwaysOnTop;
        buildMenuLevels();
        forceRepaint();
        if (m_ActionCallback) {
            m_ActionCallback(MenuAction::ToggleAlwaysOnTop);
        }
        break;
    case 2: // 只看模式（防误触）
        m_ViewOnlyMode = !m_ViewOnlyMode;
        buildMenuLevels();
        forceRepaint();
        if (m_ActionCallback) {
            m_ActionCallback(MenuAction::ToggleViewOnlyMode);
        }
        break;
    case 3: // 游戏鼠标 / 自由鼠标
        closeMenu();
        if (m_ActionCallback) {
            m_ActionCallback(MenuAction::ToggleMouseMode);
        }
        break;
    case 4: // 无损画面截图
        closeMenu();
        if (m_ActionCallback) {
            m_ActionCallback(MenuAction::CaptureStreamScreenshot);
        }
        break;
    default:
        break;
    }
}

void OverlayMenuPanel::triggerQualityChip(int chipIdx)
{
    if (chipIdx < 0 || chipIdx >= 5) return;
    const auto& spec = kQualityChips[chipIdx];
    m_StreamWidth = spec.width;
    m_StreamHeight = spec.height;
    m_StreamFps = spec.fps;
    m_BitrateKbps = spec.bitrateKbps;
    m_CommittedBitrateKbps = spec.bitrateKbps;
    closeMenu();
    if (m_StreamConfigChangeCallback) {
        m_StreamConfigChangeCallback(spec.width, spec.height, spec.fps, spec.bitrateKbps);
    }
}

void OverlayMenuPanel::buildMenuLevels()
{
    m_MenuLevels.clear();
    const QString checkMark = QString::fromUtf8("\342\234\223");

    // === Level 0: UU远程风格串流控制中心 ===
    MenuLevel top;
    top.title = uiText("串流控制中心", tr("Stream Control Center"));

    // Row 0: 内联实时码率滑块（无需进入子菜单直接拉动！）
    top.items.push_back({QString(), QString(), MenuItemType::Slider,
                         MenuAction::MenuActionMax, 0, true, false, true});

    // Row 1: 分辨率与帧率
    const QString resFpsSummary = QString::fromUtf8("%1 × %2 · %3%4")
            .arg(m_StreamWidth)
            .arg(m_StreamHeight)
            .arg(m_StreamFps)
            .arg(uiText("帧", QStringLiteral("fps")));
    top.items.push_back({uiText("分辨率与帧率", tr("Resolution & FPS")),
                         resFpsSummary, MenuItemType::SubMenu,
                         MenuAction::MenuActionMax, 6, true, false, false});

    // Row 2: 画质与色彩增强
    QStringList colorTags;
    colorTags << (m_HdrEnabled ? QStringLiteral("HDR") : QStringLiteral("SDR"));
    colorTags << (m_Yuv444Enabled ? uiText("真彩", QStringLiteral("4:4:4")) : QStringLiteral("4:2:0"));
    if (m_StatsOverlayEnabled) {
        colorTags << QStringLiteral("HUD");
    }
    top.items.push_back({uiText("色彩与画质增强", tr("Color & Quality")),
                         colorTags.join(QString::fromUtf8(" · ")), MenuItemType::SubMenu,
                         MenuAction::MenuActionMax, 7, true, false, false});

    // Row 3: 窗口与小窗透明度设置
    QString winSummary;
    if (m_IsFullscreen) {
        winSummary = uiText("全屏模式", tr("Fullscreen"));
    } else {
        winSummary = QStringLiteral("%1%2")
                .arg(m_WindowScalePercent == 100
                     ? QStringLiteral("1:1")
                     : QString::number(m_WindowScalePercent) + QStringLiteral("%"))
                .arg(m_WindowOpacityPercent < 100
                     ? QString::fromUtf8(" · %1%透").arg(m_WindowOpacityPercent)
                     : QString());
    }
    if (m_ViewOnlyMode) {
        winSummary += uiText(" · 只看", QStringLiteral(" · Lock"));
    }
    top.items.push_back({uiText("窗口与小窗设置", tr("Window Settings")),
                         winSummary, MenuItemType::SubMenu,
                         MenuAction::MenuActionMax, 8, true, false, true});

    // Row 4: 远端系统指令与多屏切换（UU远程核心效率工具箱）
    top.items.push_back({uiText("远端指令与多屏切换", tr("Remote Keys & Screens")),
                         uiText("切屏 · 任务管理器", QStringLiteral("Screens · Keys")),
                         MenuItemType::SubMenu,
                         MenuAction::MenuActionMax, 9, true, false, false});

#ifdef Q_OS_DARWIN
    // Row 5: Mac Command ⌘ 智能快捷键映射
    top.items.push_back({uiText("使用 Mac 快捷键 (⌘ → Ctrl)", tr("Mac ⌘ Shortcuts")),
                         QString(), MenuItemType::Toggle,
                         MenuAction::ToggleMacCmdShortcuts, 0, true, m_MacCmdShortcuts, true});
#endif

    // 声音与麦克风即时开关
    top.items.push_back({uiText("本机播放声音", tr("Play Host Audio")),
                         QString(), MenuItemType::Toggle,
                         MenuAction::ToggleClientAudio, 0, true, m_ClientAudioEnabled, false});
    top.items.push_back({uiText("麦克风透传", tr("Microphone")),
                         QString(), MenuItemType::Toggle,
                         MenuAction::ToggleMicrophone, 0, true, false, true});

    // 鼠标与外设
    top.items.push_back({uiText("鼠标模式", tr("Mouse")),
                         m_AbsoluteMouse ? uiText("桌面自由", tr("Desktop")) : uiText("游戏锁定", tr("Game")),
                         MenuItemType::SubMenu, MenuAction::MenuActionMax, 4, true, false, false});

    // 远端文件共享
    top.items.push_back({uiText("远端文件共享", tr("Host Files")),
                         m_FileMappingDetail, MenuItemType::Action,
                         MenuAction::ShowHostFiles, 0, true,
                         m_FileMappingState == FileMappingState::Available ||
                         m_FileMappingState == FileMappingState::Open,
                         false});

    if (m_RemoteUsbAvailable) {
        top.items.push_back(
            { uiText("USB 外设转发", tr("USB Devices")),
              m_RemoteUsbNeedsActivation ? tr("Activate device") : m_RemoteUsbDetail,
              MenuItemType::SubMenu, MenuAction::MenuActionMax, 5, true, false, false });
    }
#ifdef MOONLIGHT_ENABLE_FUNCTION_TESTS
    top.items.push_back({tr("Function Tests"),
                         tr("Developer"),
                         MenuItemType::Action,
                         MenuAction::OpenStylusReplayPanel, 0, true, false, false});
#endif
    if (m_HasGamepads) {
        top.items.push_back({uiText("手柄模拟鼠标", tr("Gamepad Mouse")),
                             QString(), MenuItemType::Toggle,
                             MenuAction::ToggleGamepadMouse, 0, true, false, false});
    }

    // 更多操作与断开返回列表
    top.items.push_back({uiText("更多操作与悬浮球设置", tr("Quick Actions")),
                         QString(), MenuItemType::SubMenu,
                         MenuAction::MenuActionMax, 1, true, false, true});
    top.items.push_back({uiText("断开并返回主界面（远端保持运行）", tr("Disconnect to Launcher")),
                         QString(), MenuItemType::Action,
                         MenuAction::Quit, 0, true, false, false});
    m_MenuLevels.push_back(top);

    // === Level 1: 更多快捷操作 ===
    MenuLevel shortcuts;
    shortcuts.title = uiText("更多快捷操作", tr("Quick Actions"));
    shortcuts.items.push_back({uiText("码率预设档位", tr("Bitrate")),
                               formatBitrateKbps(m_BitrateKbps), MenuItemType::SubMenu,
                               MenuAction::MenuActionMax, 2, true, false, false});
    shortcuts.items.push_back({uiText("悬浮球与触发方式", tr("Menu Position")),
                               QString(), MenuItemType::SubMenu,
                               MenuAction::MenuActionMax, 3, true, false, true});
    QString statsDetail = QStringLiteral("Ctrl+Alt+Shift+S");
    if (m_HasGamepads) {
        const int statsFace = m_SwapFaceButtons ? 3 : 2;
        statsDetail += QString::fromUtf8(" \xc2\xb7 ") + gamepadSelectButtonName(m_GamepadUiStyle) +
                       QStringLiteral("+") + gamepadLeftShoulderName(m_GamepadUiStyle) +
                       QStringLiteral("+") + gamepadRightShoulderName(m_GamepadUiStyle) +
                       QStringLiteral("+") + gamepadFaceButtonGlyph(m_GamepadUiStyle, statsFace);
    }
    shortcuts.items.push_back({ uiText("切换网络状态悬浮窗", tr("Performance Stats")), statsDetail, MenuItemType::Action,
                                MenuAction::ToggleStatsOverlay, 0, true, false, false });
    shortcuts.items.push_back({ uiText("无损截取当前画面（复制并存图）", tr("Capture Stream Frame")), "Ctrl+Option+S", MenuItemType::Action,
                                MenuAction::CaptureStreamScreenshot, 0, true, false, false });
    shortcuts.items.push_back({ uiText("粘贴本机剪贴板文本", tr("Paste Clipboard")), "Ctrl+Alt+Shift+V", MenuItemType::Action,
                                MenuAction::PasteText, 0, true, false, false });
    shortcuts.items.push_back({ uiText("全屏下显隐悬浮胶囊", tr("Show/Hide Capsule")), "Ctrl+Option+G", MenuItemType::Action,
                                MenuAction::ToggleHideCapsuleInFullscreen, 0, true, false, false });
    shortcuts.items.push_back({ uiText("最小化串流窗口", tr("Minimize")), "Ctrl+Alt+Shift+D", MenuItemType::Action,
                                MenuAction::ToggleMinimize, 0, true, false, true });
    shortcuts.items.push_back({ uiText("断开并返回主界面（远端保持运行）", tr("Disconnect")),
                                m_HasGamepads ? m_QuitComboGlyphs : QStringLiteral("Ctrl+Alt+Shift+Q"),
                                MenuItemType::Action, MenuAction::Quit, 0, true, false, false });
    shortcuts.items.push_back({ uiText("关闭远端游戏并断开", tr("Quit Moonlight")), "Ctrl+Alt+Shift+E", MenuItemType::Action,
                                MenuAction::QuitAndExit, 0, true, false, false });
    m_MenuLevels.push_back(shortcuts);

    // === Level 2: Bitrate (piecewise-linear scrubber row + presets) ===
    MenuLevel bitrate;
    bitrate.title = uiText("码率调节", tr("Bitrate"));
    bitrate.items.push_back({QString(), QString(), MenuItemType::Slider,
                             MenuAction::MenuActionMax, 0, true, false, true});
    static const int kBitratePresets[] = {
        1000, 2000, 5000, 10000, 20000, 30000, 50000, 100000, 150000
    };
    for (int kbps : kBitratePresets) {
        bitrate.items.push_back({formatBitrateKbps(kbps), QString(), MenuItemType::Action,
                                 MenuAction::SetBitrate, 0, true, false, false,
                                 QString::number(kbps)});
    }
    m_MenuLevels.push_back(bitrate);

    // === Level 3: Overlay menu placement ===
    MenuLevel placement;
    placement.title = uiText("悬浮球位置", tr("Menu Position"));
    placement.items.push_back({uiText("UU风格可拖拽悬浮胶囊（推荐）", tr("Floating button")), QString(), MenuItemType::Action,
                               MenuAction::SetMenuPlacementButton, 0, true, false, true});
    placement.items.push_back({uiText("顶部边缘触碰呼出", tr("Top edge")), QString(), MenuItemType::Action,
                               MenuAction::SetMenuPlacementTop, 0, true, false, false});
    placement.items.push_back({uiText("右侧边缘触碰呼出", tr("Right edge")), QString(), MenuItemType::Action,
                               MenuAction::SetMenuPlacementRight, 0, true, false, false});
    placement.items.push_back({uiText("左侧边缘触碰呼出", tr("Left edge")), QString(), MenuItemType::Action,
                               MenuAction::SetMenuPlacementLeft, 0, true, false, false});
    placement.items.push_back({uiText("隐藏（使用 Ctrl+Option+M 呼出）", tr("Disabled")), QString(), MenuItemType::Action,
                               MenuAction::SetMenuPlacementDisabled, 0, true, false, false});
    m_MenuLevels.push_back(placement);

    // === Level 4: Mouse actions ===
    MenuLevel mouse;
    mouse.title = uiText("鼠标与指针模式", tr("Mouse"));
    mouse.items.push_back({ MouseModeStatus::mouseMode(m_AbsoluteMouse), "Ctrl+Option+Enter / Ctrl+Alt+Shift+M",
                            MenuItemType::Action, MenuAction::ToggleMouseMode, 0, true, false,
                            false });
    mouse.items.push_back({ MouseModeStatus::cursorMode(m_LocalCursor), "Ctrl+Alt+Shift+C",
                            MenuItemType::Action, MenuAction::ToggleCursorHide, 0, true, false,
                            false });
    mouse.items.push_back({ tr("Toggle Sunshine cursor"), "Ctrl+Alt+Shift+N", MenuItemType::Action,
                            MenuAction::ToggleHostCursor, 0, m_SunshineCursorShortcut, false,
                            false });
    mouse.items.push_back({ m_MouseCaptured ? uiText("立即释放鼠标锁定", tr("Ungrab Mouse"))
                                            : uiText("重新捕获鼠标", tr("Capture Mouse")),
                            "Ctrl+Alt+Shift+Z", MenuItemType::Action, MenuAction::UngrabInput, 0,
                            true, false, true });
    mouse.items.push_back({ uiText("鼠标边界锁定（多屏防滑出）", tr("Pointer Region Lock")),
                            "Ctrl+Alt+Shift+L", MenuItemType::Action,
                            MenuAction::TogglePointerRegionLock, 0, true, false, false });
    m_MenuLevels.push_back(std::move(mouse));

    // === Level 5: Remote USB devices (fixed index 5) ===
    {
        MenuLevel usb;
        usb.title = uiText("USB 外设转发", tr("USB Devices"));
        if (!m_RemoteUsbAvailable || m_RemoteUsbDevices.empty()) {
            const QString emptyDetail =
                m_RemoteUsbState == RemoteUsbState::Discovering
                    ? tr("Scanning") : tr("No devices found");
            usb.items.push_back({tr("USB Devices"), emptyDetail,
                                 MenuItemType::Action,
                                 MenuAction::MenuActionMax, 0, false, false,
                                 false});
        } else {
            for (const RemoteUsbDevice& device : m_RemoteUsbDevices) {
                const bool active = !m_RemoteUsbActiveDeviceId.isEmpty() &&
                                    device.id == m_RemoteUsbActiveDeviceId;
                QString detail = device.detail;
                if (active) {
                    switch (m_RemoteUsbState) {
                    case RemoteUsbState::Opening:
                        detail = tr("Connecting — select to cancel");
                        break;
                    case RemoteUsbState::Open:
                        detail = tr("Connected — select to release");
                        break;
                    case RemoteUsbState::Stopping:
                        detail = tr("Releasing");
                        break;
                    default:
                        break;
                    }
                }
                const bool busy = m_RemoteUsbState == RemoteUsbState::Opening ||
                                  m_RemoteUsbState == RemoteUsbState::Stopping;
                const bool hasOpenDevice =
                    m_RemoteUsbState == RemoteUsbState::Open &&
                    !m_RemoteUsbActiveDeviceId.isEmpty();
                if (m_RemoteUsbNeedsActivation && device.supported) {
                    detail = tr("Select to activate");
                    if (!device.detail.isEmpty()) {
                        detail += QStringLiteral(" · ") + device.detail;
                    }
                }
                const bool canRelease = active &&
                    (m_RemoteUsbState == RemoteUsbState::Opening ||
                     m_RemoteUsbState == RemoteUsbState::Open);
                usb.items.push_back({device.label, detail,
                                     MenuItemType::Action,
                                     canRelease
                                         ? MenuAction::ReleaseRemoteUsbDevice
                                         : MenuAction::SelectRemoteUsbDevice,
                                     0,
                                     canRelease || (device.supported && !busy &&
                                         (!hasOpenDevice || active)),
                                     active,
                                     false,
                                     device.id});
            }
        }
        m_MenuLevels.push_back(std::move(usb));
    }

    // === Level 6: 分辨率与帧率 ===
    {
        MenuLevel resFps;
        resFps.title = uiText("分辨率与帧率（无缝重连生效）", tr("Resolution & FPS"));
        struct ResOption { const char* label; int w; int h; };
        static const ResOption kResOptions[4] = {
            { "3840 × 2160  (4K UHD)",    3840, 2160 },
            { "2560 × 1440  (2K QHD)",    2560, 1440 },
            { "1920 × 1080  (1080P FHD)", 1920, 1080 },
            { "1280 × 720   (720P HD)",   1280,  720 },
        };
        for (size_t i = 0; i < 4; ++i) {
            const bool active = (m_StreamWidth == kResOptions[i].w && m_StreamHeight == kResOptions[i].h);
            resFps.items.push_back({
                QString::fromUtf8(kResOptions[i].label),
                active ? checkMark : QString(),
                MenuItemType::Action,
                MenuAction::SetResolutionPreset,
                0, true, active,
                i == 3,
                QStringLiteral("%1x%2").arg(kResOptions[i].w).arg(kResOptions[i].h)
            });
        }
        static const int kFpsOptions[] = { 144, 120, 90, 60, 30 };
        for (int fpsVal : kFpsOptions) {
            const bool active = (m_StreamFps == fpsVal);
            resFps.items.push_back({
                uiText("帧率上限：", tr("Frame Limit: ")) + QStringLiteral("%1 FPS").arg(fpsVal),
                active ? checkMark : QString(),
                MenuItemType::Action,
                MenuAction::SetFpsPreset,
                0, true, active, false,
                QString::number(fpsVal)
            });
        }
        m_MenuLevels.push_back(std::move(resFps));
    }

    // === Level 7: 色彩与画质增强 ===
    {
        MenuLevel quality;
        quality.title = uiText("色彩与画质增强", tr("Color & Quality"));
        quality.items.push_back({uiText("HDR 高动态范围", tr("Enable HDR")),
                                 QString(), MenuItemType::Toggle,
                                 MenuAction::ToggleHdr, 0, true, m_HdrEnabled, false});
        quality.items.push_back({uiText("真彩模式 (YUV 4:4:4 无损文字)", tr("YUV 4:4:4 True Color")),
                                 QString(), MenuItemType::Toggle,
                                 MenuAction::ToggleYUV444, 0, true, m_Yuv444Enabled, true});
        quality.items.push_back({uiText("垂直同步 (V-Sync 防撕裂)", tr("V-Sync")),
                                 QString(), MenuItemType::Toggle,
                                 MenuAction::ToggleVsync, 0, true, m_VsyncEnabled, false});
        quality.items.push_back({uiText("帧率平滑 (Frame Pacing)", tr("Frame Pacing")),
                                 QString(), MenuItemType::Toggle,
                                 MenuAction::ToggleFramePacing, 0, m_VsyncEnabled,
                                 m_VsyncEnabled && m_FramePacingEnabled, true});
        quality.items.push_back({uiText("常驻显示网络与解码状态 (HUD)", tr("Always Show Network Stats")),
                                 QString(), MenuItemType::Toggle,
                                 MenuAction::ToggleStatsOverlay, 0, true, m_StatsOverlayEnabled, false});
        m_MenuLevels.push_back(std::move(quality));
    }

    // === Level 8: 窗口与小窗设置 ===
    {
        MenuLevel win;
        win.title = uiText("窗口与小窗设置", tr("Window Settings"));
        if (m_IsFullscreen) {
            win.items.push_back({uiText("↙ 立即退回窗口化界面", tr("Exit Fullscreen to Windowed")),
                                 QStringLiteral("Ctrl+Opt+Enter"), MenuItemType::Action,
                                 MenuAction::ExitFullScreenToWindowed, 0, true, false, true});
        } else {
            win.items.push_back({uiText("⛶ 进入全屏模式", tr("Enter Fullscreen")),
                                 QStringLiteral("Ctrl+Opt+Enter"), MenuItemType::Action,
                                 MenuAction::ToggleFullScreen, 0, true, false, true});
        }
        win.items.push_back({uiText("窗口尺寸：自适应桌面 (82%)", tr("Adaptive Size (82%)")),
                             (!m_IsFullscreen && m_WindowScalePercent == 82) ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowScale82, 0, true, false, false});
        win.items.push_back({uiText("窗口尺寸：中等窗口 (65%)", tr("Medium Window (65%)")),
                             (!m_IsFullscreen && m_WindowScalePercent == 65) ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowScale65, 0, true, false, false});
        win.items.push_back({uiText("窗口尺寸：紧凑小窗 (45%)", tr("Small Window (45%)")),
                             (!m_IsFullscreen && m_WindowScalePercent == 45) ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowScale45, 0, true, false, false});
        win.items.push_back({uiText("窗口尺寸：实际大小 1:1", tr("Original Size 1:1")),
                             (!m_IsFullscreen && m_WindowScalePercent == 100) ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowScale100, 0, true, false, true});
        win.items.push_back({uiText("小窗置顶模式 (Always on Top)", tr("Pin Window on Top")),
                             QString(), MenuItemType::Toggle,
                             MenuAction::ToggleAlwaysOnTop, 0, true, m_AlwaysOnTop, false});
        win.items.push_back({uiText("启用观看模式（只看不控防误触）", tr("View-Only Lock Mode")),
                             QString(), MenuItemType::Toggle,
                             MenuAction::ToggleViewOnlyMode, 0, true, m_ViewOnlyMode, false});
        win.items.push_back({uiText("全屏闲置自动贴边半隐悬浮球", tr("Auto-Tuck Capsule in Fullscreen")),
                             QString(), MenuItemType::Toggle,
                             MenuAction::ToggleFullscreenAutoTuck, 0, true, m_FullscreenAutoTuck, true});
        win.items.push_back({uiText("窗口不透明度：100%", tr("Opacity: 100%")),
                             m_WindowOpacityPercent == 100 ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowOpacity100, 0, true, false, false});
        win.items.push_back({uiText("窗口不透明度：85%", tr("Opacity: 85%")),
                             m_WindowOpacityPercent == 85 ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowOpacity85, 0, true, false, false});
        win.items.push_back({uiText("窗口不透明度：70%", tr("Opacity: 70%")),
                             m_WindowOpacityPercent == 70 ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowOpacity70, 0, true, false, false});
        win.items.push_back({uiText("窗口不透明度：55%", tr("Opacity: 55%")),
                             m_WindowOpacityPercent == 55 ? checkMark : QString(),
                             MenuItemType::Action, MenuAction::SetWindowOpacity55, 0, true, false, false});
        m_MenuLevels.push_back(std::move(win));
    }

    // === Level 9: 远端系统指令与多屏切换（UU远程风格效率工具箱） ===
    {
        MenuLevel remoteTools;
        remoteTools.title = uiText("远端指令与多屏切换", tr("Remote Keys & Screens"));
        remoteTools.items.push_back({uiText("循环切换下一块远端显示器", tr("Cycle Next Remote Display")),
                                     QStringLiteral("Ctrl+Opt+D"), MenuItemType::Action,
                                     MenuAction::SwitchRemoteScreenNext, 0, true, false, false});
        remoteTools.items.push_back({uiText("切换至显示器 1（主屏）", tr("Switch to Display 1")),
                                     QStringLiteral("Ctrl+Alt+Shift+F1"), MenuItemType::Action,
                                     MenuAction::SwitchRemoteScreen1, 0, true, false, false});
        remoteTools.items.push_back({uiText("切换至显示器 2（副屏）", tr("Switch to Display 2")),
                                     QStringLiteral("Ctrl+Alt+Shift+F2"), MenuItemType::Action,
                                     MenuAction::SwitchRemoteScreen2, 0, true, false, false});
        remoteTools.items.push_back({uiText("切换至显示器 3", tr("Switch to Display 3")),
                                     QStringLiteral("Ctrl+Alt+Shift+F3"), MenuItemType::Action,
                                     MenuAction::SwitchRemoteScreen3, 0, true, false, true});

        remoteTools.items.push_back({uiText("打开任务管理器", tr("Open Task Manager")),
                                     QStringLiteral("Ctrl+Shift+Esc"), MenuItemType::Action,
                                     MenuAction::SendTaskManager, 0, true, false, false});
        remoteTools.items.push_back({uiText("显示 / 恢复远端桌面", tr("Show / Restore Desktop")),
                                     QStringLiteral("Win+D"), MenuItemType::Action,
                                     MenuAction::SendShowDesktop, 0, true, false, false});
        remoteTools.items.push_back({uiText("打开文件资源管理器", tr("Open File Explorer")),
                                     QStringLiteral("Win+E"), MenuItemType::Action,
                                     MenuAction::SendFileExplorer, 0, true, false, false});
        remoteTools.items.push_back({uiText("切换远端活动窗口", tr("Switch Remote Window")),
                                     QStringLiteral("Alt+Tab"), MenuItemType::Action,
                                     MenuAction::SendAltTab, 0, true, false, false});
        remoteTools.items.push_back({uiText("远端区域截图工具", tr("Remote Snipping Tool")),
                                     QStringLiteral("Win+Shift+S"), MenuItemType::Action,
                                     MenuAction::SendWinShiftS, 0, true, false, true});
        remoteTools.items.push_back({uiText("发送安全界面组合键", tr("Send Ctrl+Alt+Del")),
                                     QStringLiteral("Ctrl+Alt+Del"), MenuItemType::Action,
                                     MenuAction::SendCtrlAltDel, 0, true, false, false});
        remoteTools.items.push_back({uiText("锁定远端电脑防窥", tr("Lock Remote PC")),
                                     QStringLiteral("Win+L"), MenuItemType::Action,
                                     MenuAction::SendLockWorkstation, 0, true, false, false});
        remoteTools.items.push_back({uiText("关闭远端当前窗口", tr("Close Remote Window")),
                                     QStringLiteral("Alt+F4"), MenuItemType::Action,
                                     MenuAction::SendAltF4, 0, true, false, false});
        m_MenuLevels.push_back(std::move(remoteTools));
    }

    if (m_CurrentLevel >= static_cast<int>(m_MenuLevels.size())) {
        m_CurrentLevel = 0;
    }

    refreshBitrateDetails();
}

void OverlayMenuPanel::updateStreamingParamsState(bool isFullscreen,
                                                  int streamWidth,
                                                  int streamHeight,
                                                  int streamFps,
                                                  bool hdrEnabled,
                                                  bool yuv444Enabled,
                                                  bool vsyncEnabled,
                                                  bool framePacingEnabled,
                                                  bool statsOverlayEnabled,
                                                  bool clientAudioEnabled,
                                                  bool alwaysOnTop,
                                                  int windowScalePercent,
                                                  int windowOpacityPercent,
                                                  bool viewOnlyMode,
                                                  bool macCmdShortcuts,
                                                  bool fullscreenAutoTuck,
                                                  int liveRttMs,
                                                  int liveFps)
{
    m_IsFullscreen = isFullscreen;
    m_StreamWidth = streamWidth;
    m_StreamHeight = streamHeight;
    m_StreamFps = streamFps;
    m_HdrEnabled = hdrEnabled;
    m_Yuv444Enabled = yuv444Enabled;
    m_VsyncEnabled = vsyncEnabled;
    m_FramePacingEnabled = framePacingEnabled;
    m_StatsOverlayEnabled = statsOverlayEnabled;
    m_ClientAudioEnabled = clientAudioEnabled;
    m_AlwaysOnTop = alwaysOnTop;
    m_WindowScalePercent = windowScalePercent;
    m_WindowOpacityPercent = windowOpacityPercent;
    m_ViewOnlyMode = viewOnlyMode;
    m_MacCmdShortcuts = macCmdShortcuts;
    m_FullscreenAutoTuck = fullscreenAutoTuck;
    m_LiveRttMs = liveRttMs;
    m_LiveFps = liveFps;

    buildMenuLevels();
    if (m_Visible) {
        repositionWindow();
        forceRepaint();
    }
}

void OverlayMenuPanel::updateMouseState(bool absolute, bool localCursor, bool sunshineHost,
                                        bool captured)
{
    if (m_AbsoluteMouse == absolute && m_LocalCursor == localCursor &&
        m_SunshineCursorShortcut == sunshineHost && m_MouseCaptured == captured) {
        return;
    }
    m_AbsoluteMouse = absolute;
    m_LocalCursor = localCursor;
    m_SunshineCursorShortcut = sunshineHost;
    m_MouseCaptured = captured;
    buildMenuLevels();
    if (m_Visible) {
        repositionWindow();
        forceRepaint();
    }
}

// ---------------------------------------------------------------------------
// Dynamic state updates
// ---------------------------------------------------------------------------

void OverlayMenuPanel::updateMicrophoneState(bool enabled)
{
    if (m_MenuLevels.empty()) return;
    for (auto& item : m_MenuLevels[0].items) {
        if (item.action == MenuAction::ToggleMicrophone) {
            item.toggleState = enabled;
            forceRepaint();
            break;
        }
    }
}

void OverlayMenuPanel::updateGamepadMouseState(bool enabled)
{
    if (m_MenuLevels.empty()) return;
    for (auto& item : m_MenuLevels[0].items) {
        if (item.action == MenuAction::ToggleGamepadMouse) {
            item.toggleState = enabled;
            forceRepaint();
            break;
        }
    }
}

void OverlayMenuPanel::updateBitrateState(int bitrateKbps)
{
    if (m_MenuLevels.empty()) return;

    if (m_BitrateCommitTimer.isActive()) {
        // A scrub is still pending commit; it will land shortly and update
        // the preference. Don't clobber the slider with the stale value.
        return;
    }

    m_BitrateKbps = qBound(kBitrateMinKbps, bitrateKbps, kBitrateMaxKbps);
    m_CommittedBitrateKbps = m_BitrateKbps;
    refreshBitrateDetails();
    forceRepaint();
}

// ---------------------------------------------------------------------------
// Bitrate slider row
// ---------------------------------------------------------------------------

QString OverlayMenuPanel::formatBitrateKbps(int kbps)
{
    if (kbps >= 1000000) {
        const bool whole = kbps % 1000000 == 0;
        return QStringLiteral("%1 Gbps").arg(kbps / 1000000.0, 0, 'f', whole ? 0 : 1);
    }
    if (kbps >= 1000) {
        const bool whole = kbps % 1000 == 0;
        return QStringLiteral("%1 Mbps").arg(kbps / 1000.0, 0, 'f', whole ? 0 : 1);
    }
    return QStringLiteral("%1 kbps").arg(kbps);
}

void OverlayMenuPanel::refreshBitrateDetails()
{
    if (m_MenuLevels.empty()) return;

    // Current bitrate as detail text on the Bitrate category (level 0 or level 1)
    for (int lvl = 0; lvl <= 1 && lvl < (int)m_MenuLevels.size(); ++lvl) {
        for (auto& item : m_MenuLevels[lvl].items) {
            if (item.type == MenuItemType::SubMenu && item.targetLevel == 2) {
                item.detail = formatBitrateKbps(m_BitrateKbps);
            }
        }
    }

    // Mark the active preset (✓) in level 2; custom values stay unmarked
    // since the scrubber row itself shows the exact value.
    if ((int)m_MenuLevels.size() > 2) {
        for (auto& item : m_MenuLevels[2].items) {
            if (item.action == MenuAction::SetBitrate) {
                item.detail = (item.payload.toInt() == m_BitrateKbps)
                                  ? QString::fromUtf8("\342\234\223") : QString();
            }
        }
    }
}

double OverlayMenuPanel::bitrateFraction() const
{
    return qBound(0.0, bitrateToSliderPosition(m_BitrateKbps) / kBitrateSliderMax, 1.0);
}

void OverlayMenuPanel::setBitrateKbps(int bitrateKbps)
{
    bitrateKbps = qBound(kBitrateMinKbps, bitrateKbps, kBitrateMaxKbps);
    bitrateKbps = sliderPositionToBitrate(bitrateToSliderPosition(bitrateKbps));
    if (bitrateKbps == m_BitrateKbps) return;

    m_BitrateKbps = bitrateKbps;
    refreshBitrateDetails();
    m_BitrateCommitTimer.start(kBitrateCommitDelayMs);
    forceRepaint();
}

void OverlayMenuPanel::setBitrateFromFraction(double fraction)
{
    fraction = qBound(0.0, fraction, 1.0);
    setBitrateKbps(sliderPositionToBitrate(fraction * kBitrateSliderMax));
}

void OverlayMenuPanel::adjustBitrateStep(int direction, int multiplier)
{
    const double position = bitrateToSliderPosition(m_BitrateKbps);
    const int alignedPosition = direction > 0 ? qFloor(position) : qCeil(position);
    const int nextPosition = alignedPosition + direction * qMax(1, multiplier);
    setBitrateKbps(sliderPositionToBitrate(nextPosition));
}

void OverlayMenuPanel::commitBitrateNow()
{
    m_BitrateCommitTimer.stop();
    if (m_BitrateKbps == m_CommittedBitrateKbps) return;

    m_CommittedBitrateKbps = m_BitrateKbps;
    if (m_BitrateChangeCallback) {
        m_BitrateChangeCallback(m_BitrateKbps);
    }
}

void OverlayMenuPanel::selectBitratePreset(const MenuItem& item)
{
    // Presets snap the scrubber and commit immediately, but keep the menu
    // open so the value can be fine-tuned right away.
    beginInteraction();
    m_BitrateKbps = qBound(kBitrateMinKbps, item.payload.toInt(), kBitrateMaxKbps);
    refreshBitrateDetails();
    commitBitrateNow();
    forceRepaint();
}

OverlayMenuPanel::SliderRowRects OverlayMenuPanel::sliderRowRects(int contentWidth, int itemY) const
{
    const int textPad = 16;
    const int buttonSize = 22;
    const int buttonGap = 4;

    SliderRowRects r;
    r.value = QRect(textPad, itemY, 78, m_ItemHeight);
    r.plus = QRect(contentWidth - textPad - buttonSize,
                   itemY + (m_ItemHeight - buttonSize) / 2, buttonSize, buttonSize);
    r.minus = QRect(r.plus.x() - buttonSize - buttonGap, r.plus.y(),
                    buttonSize, buttonSize);
    const int trackLeft = r.value.right() + 1 + 8;
    const int trackRight = r.minus.x() - 6;
    r.track = QRect(trackLeft, itemY + m_ItemHeight / 2 - 3,
                    qMax(0, trackRight - trackLeft), 6);
    return r;
}

OverlayMenuPanel::SliderZone OverlayMenuPanel::sliderZoneAt(const QPoint& windowPos, int rowIdx) const
{
    const auto& items = m_MenuLevels[m_CurrentLevel].items;
    if (rowIdx < 0 || rowIdx >= (int)items.size()
            || items[rowIdx].type != MenuItemType::Slider) {
        return SliderZone::None;
    }

    // Row rects live in content coordinates; callers hand us window coords.
    const QPoint contentPos = windowPos - QPoint(m_ShadowMargin, m_ShadowMargin);
    const int itemY = itemsTopOffset() + rowIdx * m_ItemHeight;
    const SliderRowRects r = sliderRowRects(width() - 2 * m_ShadowMargin, itemY);

    // Buttons win over the track so their hit area feels solid.
    if (r.minus.adjusted(-2, -2, 2, 2).contains(contentPos)) return SliderZone::Minus;
    if (r.plus.adjusted(-2, -2, 2, 2).contains(contentPos)) return SliderZone::Plus;
    if (QRect(r.track.x() - 4, itemY, r.track.width() + 8, m_ItemHeight).contains(contentPos)) {
        return SliderZone::Track;
    }
    return SliderZone::None;
}

void OverlayMenuPanel::gamepadAdjustSlider(int direction)
{
    if (!m_Visible) return;
    const auto& items = m_MenuLevels[m_CurrentLevel].items;

    // D-pad left/right anywhere in the scrubber's submenu drives the slider;
    // focus follows so the highlight shows what is being adjusted.
    int rowIdx = -1;
    for (int i = 0; i < (int)items.size(); i++) {
        if (items[i].type == MenuItemType::Slider) {
            rowIdx = i;
            break;
        }
    }
    if (rowIdx < 0) return;

    beginInteraction();
    if (m_HoveredIndex != rowIdx) {
        m_HoveredIndex = rowIdx;
        m_SliderAdjustStreak = 0;
        forceRepaint();
    }
    if (m_SliderAdjustClock.isValid() && m_SliderAdjustClock.elapsed() <= 350) {
        m_SliderAdjustStreak++;
    } else {
        m_SliderAdjustStreak = 0;
    }
    m_SliderAdjustClock.start();
    // 1x → 2x → 4x → 8x (capped) while the d-pad is held or rapidly tapped.
    adjustBitrateStep(direction, 1 << qMin(m_SliderAdjustStreak / 2, 3));
}

void OverlayMenuPanel::updateMenuPositionState(MenuAction activePlacementAction)
{
    if (m_MenuLevels.size() <= 3) {
        return;
    }

    QString activeLabel;
    for (auto& item : m_MenuLevels[3].items) {
        const bool active = item.action == activePlacementAction;
        item.detail = active ? QString::fromUtf8("\342\234\223") : QString();
        if (active) {
            activeLabel = item.label;
        }
    }

    if (m_MenuLevels.size() > 1) {
        for (auto& item : m_MenuLevels[1].items) {
            if (item.type == MenuItemType::SubMenu && item.targetLevel == 3) {
                item.detail = activeLabel;
                break;
            }
        }
    }
    forceRepaint();
}

void OverlayMenuPanel::updateFileMappingState(FileMappingState state, const QString& detail)
{
    m_FileMappingState = state;
    m_FileMappingDetail = detail;

    if (m_MenuLevels.empty()) return;
    for (auto& item : m_MenuLevels[0].items) {
        if (item.action == MenuAction::ShowHostFiles) {
            item.detail = detail;
            item.toggleState = state == FileMappingState::Available ||
                               state == FileMappingState::Open;
            forceRepaint();
            break;
        }
    }
}

void OverlayMenuPanel::updateRemoteUsbState(
    bool available,
    RemoteUsbState state,
    std::vector<RemoteUsbDevice> devices,
    const QString& activeDeviceId,
    const QString& detail)
{
    m_RemoteUsbAvailable = available;
    m_RemoteUsbState = state;
    m_RemoteUsbDevices = std::move(devices);
    m_RemoteUsbActiveDeviceId = activeDeviceId;
    m_RemoteUsbNeedsActivation =
        available && state == RemoteUsbState::Available && activeDeviceId.isEmpty() &&
        std::any_of(m_RemoteUsbDevices.cbegin(), m_RemoteUsbDevices.cend(),
                    [](const RemoteUsbDevice& device) { return device.supported; });
    m_RemoteUsbDetail = detail;
    const int previousLevel = m_CurrentLevel;
    buildMenuLevels();
    if (m_Visible && previousLevel == 5 && m_MenuLevels.size() > 5) {
        m_CurrentLevel = 5;
    }
    if (m_Visible) {
        repositionWindow();
    }
    forceRepaint();
}

void OverlayMenuPanel::dispatchActionItem(const MenuItem& item)
{
    // USB callbacks can synchronously rebuild the device list. Own the payload
    // before calling out so a refresh cannot invalidate the selected identity.
    const QString payload = item.payload;
    if (item.action == MenuAction::SelectRemoteUsbDevice) {
        beginInteraction();
        if (m_RemoteUsbDeviceCallback) {
            m_RemoteUsbDeviceCallback(payload);
        }
        return;
    }
    if (item.action == MenuAction::ReleaseRemoteUsbDevice) {
        beginInteraction();
        if (m_RemoteUsbReleaseCallback) {
            m_RemoteUsbReleaseCallback();
        }
        return;
    }
    if (item.action == MenuAction::SetResolutionPreset) {
        const QStringList parts = payload.split(QLatin1Char('x'));
        if (parts.size() == 2) {
            const int w = parts[0].toInt();
            const int h = parts[1].toInt();
            if (w > 0 && h > 0) {
                m_StreamWidth = w;
                m_StreamHeight = h;
                closeMenu();
                if (m_StreamConfigChangeCallback) {
                    m_StreamConfigChangeCallback(w, h, m_StreamFps, 0);
                }
                return;
            }
        }
    }
    if (item.action == MenuAction::SetFpsPreset) {
        const int fps = payload.toInt();
        if (fps > 0) {
            m_StreamFps = fps;
            closeMenu();
            if (m_StreamConfigChangeCallback) {
                m_StreamConfigChangeCallback(m_StreamWidth, m_StreamHeight, fps, 0);
            }
            return;
        }
    }
    closeMenu();
    if (m_ActionCallback) {
        m_ActionCallback(item.action);
    }
}

// ---------------------------------------------------------------------------
// Show / hide / navigate
// ---------------------------------------------------------------------------

void OverlayMenuPanel::showAtRightEdge(int parentX, int parentY, int parentW, int parentH,
                                       std::optional<QPoint> pointerGlobalPosition,
                                       bool closeWhenPointerOutside)
{
    m_AnchorMode = AnchorMode::RightEdge;
    m_ParentX = parentX;
    m_ParentY = parentY;
    m_ParentW = parentW;
    m_ParentH = parentH;
    m_TriggerPosition = pointerGlobalPosition;
    m_CloseWhenPointerOutside = closeWhenPointerOutside && pointerGlobalPosition.has_value();
    showInternal();
}

void OverlayMenuPanel::showAtLeftEdge(int parentX, int parentY, int parentW, int parentH,
                                      std::optional<QPoint> pointerGlobalPosition,
                                      bool closeWhenPointerOutside)
{
    m_AnchorMode = AnchorMode::LeftEdge;
    m_ParentX = parentX;
    m_ParentY = parentY;
    m_ParentW = parentW;
    m_ParentH = parentH;
    m_TriggerPosition = pointerGlobalPosition;
    m_CloseWhenPointerOutside = closeWhenPointerOutside && pointerGlobalPosition.has_value();
    showInternal();
}

void OverlayMenuPanel::showAtTopEdge(int parentX, int parentY, int parentW, int parentH,
                                     std::optional<QPoint> pointerGlobalPosition,
                                     bool closeWhenPointerOutside)
{
    m_AnchorMode = AnchorMode::TopEdge;
    m_ParentX = parentX;
    m_ParentY = parentY;
    m_ParentW = parentW;
    m_ParentH = parentH;
    m_TriggerPosition = pointerGlobalPosition;
    m_CloseWhenPointerOutside = closeWhenPointerOutside && pointerGlobalPosition.has_value();
    showInternal();
}

void OverlayMenuPanel::showAtCursor(int parentX, int parentY, int parentW, int parentH,
                                    const QPoint& cursorPosition, bool pointerTriggered)
{
    m_AnchorMode = AnchorMode::AtCursor;
    m_ParentX = parentX;
    m_ParentY = parentY;
    m_ParentW = parentW;
    m_ParentH = parentH;
    m_TriggerPosition = cursorPosition;
    m_CloseWhenPointerOutside = pointerTriggered;
    showInternal();
}

void OverlayMenuPanel::showInternal()
{
    m_LeaveTimer.stop();
    m_CurrentLevel = 0;
    m_HoveredIndex = -1;
    m_ContentOffset = 0;
    m_WheelAccum = 0;
    m_SliderDragging = false;
    m_SliderPressedZone = SliderZone::None;
    m_SliderHotZone = SliderZone::None;

    // If closing animation is in progress, cancel it
    if (m_Closing) {
        m_OpacityAnim->stop();
        m_SlideAnim->stop();
        m_Closing = false;
    }

    m_Visible = true;
    m_ShowTimer.start();

    // Calculate target geometry
    repositionWindow();
    m_TargetPosition = position();

    // Slide direction depends on anchor mode
    const bool verticalSlide = m_AnchorMode == AnchorMode::TopEdge;
    const int slideDirection = (m_AnchorMode == AnchorMode::LeftEdge || verticalSlide) ? -1 : 1;
    const int slideDistance = 8;
    const int targetCoordinate = verticalSlide ? m_TargetPosition.y() : m_TargetPosition.x();
    const int startCoordinate = targetCoordinate + slideDistance * slideDirection;
    m_SlideAnim->setPropertyName(verticalSlide ? QByteArrayLiteral("y") : QByteArrayLiteral("x"));
    if (verticalSlide) {
        setY(startCoordinate);
    }
    else {
        setX(startCoordinate);
    }
    setOpacity(0.0);

    show();
    raise();

    // Animate slide
    m_SlideAnim->setDuration(120);
    m_SlideAnim->setStartValue(startCoordinate);
    m_SlideAnim->setEndValue(targetCoordinate);
    m_SlideAnim->setEasingCurve(QEasingCurve::OutQuad);

    // Short, mechanical reveal.
    m_OpacityAnim->setDuration(120);
    m_OpacityAnim->setStartValue(0.0);
    m_OpacityAnim->setEndValue(1.0);
    m_OpacityAnim->setEasingCurve(QEasingCurve::OutQuad);

    m_SlideAnim->start();
    m_OpacityAnim->start();

    if (m_CloseWhenPointerOutside && !OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)) {
        schedulePointerOutsideCheck();
    }

    forceRepaint();
}

void OverlayMenuPanel::schedulePointerOutsideCheck()
{
    if (!m_Visible || !m_CloseWhenPointerOutside) {
        return;
    }

    const qint64 remainingGrace = PointerGracePeriodMs - m_ShowTimer.elapsed();
    if (remainingGrace > 0) {
        m_LeaveTimer.start(static_cast<int>(remainingGrace));
    } else if (OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)) {
        m_LeaveTimer.start(0);
    } else {
        m_LeaveTimer.start(PointerCheckIntervalMs);
    }
}

void OverlayMenuPanel::repositionWindow()
{
    int qpX = m_ParentX;
    int qpY = m_ParentY;
    int qpW = m_ParentW;
    int qpH = m_ParentH;

    int itemCount  = (int)m_MenuLevels[m_CurrentLevel].items.size();
    int menuHeight = itemsTopOffset() + itemCount * m_ItemHeight + m_Padding;
    if (m_HasGamepads) {
        menuHeight += kGamepadHintBarHeight;
    }

    const QPoint triggerPosition = m_TriggerPosition.value_or(QPoint());

    int cx, cy; // content top-left position

    switch (m_AnchorMode) {
    case AnchorMode::LeftEdge:
        cx = qpX + 8;
        if (m_TriggerPosition.has_value()) {
            cy = triggerPosition.y() - m_TitleHeight - m_Padding - m_ItemHeight / 2;
        }
        else {
            cy = qpY + (qpH - menuHeight) / 2;
        }
        break;

    case AnchorMode::TopEdge:
        if (m_TriggerPosition.has_value()) {
            cx = triggerPosition.x() - m_MenuWidth / 2;
        }
        else {
            cx = qpX + (qpW - m_MenuWidth) / 2;
        }
        cy = qpY + 8;
        break;

    case AnchorMode::AtCursor: {
        // Center horizontally beneath/around the floating capsule so cursor lands naturally inside
        cx = triggerPosition.x() - m_MenuWidth / 2;
        cy = qMax(qpY + 8, triggerPosition.y() - 10);
        break;
    }

    case AnchorMode::RightEdge:
    default:
        cx = qpX + qpW - m_MenuWidth - 8;
        if (m_TriggerPosition.has_value()) {
            cy = triggerPosition.y() - m_TitleHeight - m_Padding - m_ItemHeight / 2;
        }
        else {
            cy = qpY + (qpH - menuHeight) / 2;
        }
        break;
    }

    // Clamp within the parent. If the menu is larger than the streaming
    // window, keep its origin visible instead of pushing it past an edge.
    cx = qpW >= m_MenuWidth
            ? qBound(qpX, cx, qpX + qpW - m_MenuWidth)
            : qpX;
    cy = qpH >= menuHeight
            ? qBound(qpY, cy, qpY + qpH - menuHeight)
            : qpY;

    // Window includes shadow margin around content
    setGeometry(cx - m_ShadowMargin, cy - m_ShadowMargin,
                m_MenuWidth + 2 * m_ShadowMargin, menuHeight + 2 * m_ShadowMargin);
}

void OverlayMenuPanel::navigateToLevel(int level)
{
    if (level < 0 || level >= (int)m_MenuLevels.size()) return;

    // Explicit navigation commits to interacting with the menu. A shorter
    // submenu can resize out from under the pointer, so keep it open until
    // an action or explicit dismissal instead of racing a leave timeout.
    beginInteraction();
    bool goingForward = level > m_CurrentLevel;
    m_ContentSlideAnim->stop();
    m_ContentOffset = 0;

    m_CurrentLevel = level;
    m_HoveredIndex = -1;
    repositionWindow();

    if (goingForward) {
        // Forward: content slides in from right
        m_ContentSlideAnim->setStartValue(8.0);
        m_ContentSlideAnim->setEndValue(0.0);
        m_ContentSlideAnim->start();
    } else {
        // Back: instant switch, no animation (avoids jarring resize + slide combo)
        forceRepaint();
    }
}

void OverlayMenuPanel::beginInteraction()
{
    m_CloseWhenPointerOutside = false;
    m_LeaveTimer.stop();
}

void OverlayMenuPanel::dismissOnOutsideClick(const QPoint& parentPosition)
{
    if (m_Visible && !geometry().contains(parentPosition)) {
        closeMenu();
    }
}

void OverlayMenuPanel::dismissOnOutsidePointerMove(const QPoint& parentPosition)
{
    if (!m_Visible || !m_CloseWhenPointerOutside || m_ShowTimer.elapsed() < PointerGracePeriodMs) {
        return;
    }

    if (!geometry().contains(parentPosition)) {
        closeMenu();
    }
}

void OverlayMenuPanel::closeMenu()
{
    m_LeaveTimer.stop();
    if (!m_Visible) return;
    if (m_Closing) return;  // already animating close

    m_Visible = false;
    m_Closing = true;
    m_HoveredIndex = -1;
    m_WheelAccum = 0;

    // A close can land mid-drag (e.g. window focus loss). Drop the drag and
    // the mouse grab so the next show doesn't treat motion as scrubbing.
    if (m_SliderDragging) {
        m_SliderDragging = false;
        setMouseGrabEnabled(false);
    }
    m_SliderPressedZone = SliderZone::None;
    m_SliderHotZone = SliderZone::None;

    // Stop any show/level animations
    m_SlideAnim->stop();
    m_OpacityAnim->stop();
    m_ContentSlideAnim->stop();
    m_ContentOffset = 0;

    // Animate away from the edge that opened the menu.
    const bool verticalSlide = m_AnchorMode == AnchorMode::TopEdge;
    const int slideDirection = (m_AnchorMode == AnchorMode::LeftEdge || verticalSlide) ? -1 : 1;
    const int slideDistance = 8;
    const int startCoordinate = verticalSlide ? y() : x();
    m_SlideAnim->setPropertyName(verticalSlide ? QByteArrayLiteral("y") : QByteArrayLiteral("x"));
    m_SlideAnim->setDuration(120);
    m_SlideAnim->setStartValue(startCoordinate);
    m_SlideAnim->setEndValue(startCoordinate + slideDistance * slideDirection);
    m_SlideAnim->setEasingCurve(QEasingCurve::OutQuad);

    // Animate opacity: current → 0
    m_OpacityAnim->setDuration(120);
    m_OpacityAnim->setStartValue(opacity());
    m_OpacityAnim->setEndValue(0.0);
    m_OpacityAnim->setEasingCurve(QEasingCurve::OutQuad);

    // When fade-out completes, finalize (use disconnect to emulate single-shot for Qt 5 compat)
    auto conn = std::make_shared<QMetaObject::Connection>();
    *conn = connect(m_OpacityAnim, &QPropertyAnimation::finished, this, [this, conn]() {
        disconnect(*conn);
        m_Closing = false;
        m_CurrentLevel = 0;
        hide();
        setOpacity(1.0);   // reset for next show
        if (m_CloseCallback) {
            m_CloseCallback();
        }
    });

    m_SlideAnim->start();
    m_OpacityAnim->start();
}

int OverlayMenuPanel::itemAtPos(const QPoint& pos) const
{
    // Adjust for shadow margin
    int lx = pos.x() - m_ShadowMargin;
    int ly = pos.y() - m_ShadowMargin;
    if (lx < 0 || lx >= m_MenuWidth || ly < 0) return -1;

    int titleH = m_TitleHeight;

    if (ly < titleH) {
        if (lx >= m_MenuWidth - m_TitleHeight) {
            return -3; // close button
        }
        if (m_CurrentLevel > 0) {
            return -2; // back button
        }
        return -1;
    }

    if (m_CurrentLevel == 0) {
        const QPoint contentPt(lx, ly);
        for (int t = 0; t < 5; ++t) {
            if (quickTileRect(t, m_MenuWidth).contains(contentPt)) {
                return -10 - t; // -10 .. -14
            }
        }
        for (int c = 0; c < 5; ++c) {
            if (qualityChipRect(c, m_MenuWidth).contains(contentPt)) {
                return -20 - c; // -20 .. -24
            }
        }
    }

    int localY = ly - itemsTopOffset();
    if (localY < 0) return -1;
    int idx = localY / m_ItemHeight;
    const auto& items = m_MenuLevels[m_CurrentLevel].items;
    if (idx < 0 || idx >= (int)items.size()) return -1;
    return idx;
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------

void OverlayMenuPanel::paintOverlay(QPainter& p)
{
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    int w = width();
    int h = height();
    int sm = m_ShadowMargin;
    int cw = w - 2 * sm;   // content width
    int ch = h - 2 * sm;   // content height

    // Clear to transparent
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(0, 0, w, h, Qt::transparent);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    // Multi-layer soft rounded shadow + UU-style dark frosted surface
    {
        QPainterPath shadowOuter;
        shadowOuter.addRoundedRect(QRectF(sm - 2, sm + 3, cw + 4, ch + 4), 14.0, 14.0);
        p.fillPath(shadowOuter, QColor(0, 0, 0, 75));

        QPainterPath shadowInner;
        shadowInner.addRoundedRect(QRectF(sm, sm + 2, cw, ch + 1), 12.0, 12.0);
        p.fillPath(shadowInner, QColor(0, 0, 0, 120));
    }

    p.save();
    p.translate(sm, sm);

    QPainterPath cardPath;
    cardPath.addRoundedRect(QRectF(0.5, 0.5, cw - 1.0, ch - 1.0), 12.0, 12.0);
    p.fillPath(cardPath, MenuSurface);
    p.setPen(QPen(MenuLine, 1.0));
    p.drawPath(cardPath);
    p.setClipPath(cardPath);

    // Header separator line
    p.setPen(QPen(MenuLine, 1.0));
    p.drawLine(0, m_TitleHeight - 1, cw, m_TitleHeight - 1);

    const auto drawIcon = [&](const QString &name, const QRect &rect, qreal opacity = 1.0) {
        const auto icon = m_MenuIcons.constFind(name);
        if (icon == m_MenuIcons.cend()) return;
        p.save();
        p.setOpacity(opacity);
        icon.value().paint(&p, rect, Qt::AlignCenter, QIcon::Normal, QIcon::Off);
        p.restore();
    };

    // --- Title bar: back navigation on sub-levels and close on every level ---
    const auto& level = m_MenuLevels[m_CurrentLevel];
    int textPad = 14;
    int titleH = m_TitleHeight;
    const bool backHovered = m_CurrentLevel > 0 && m_HoveredIndex == -2;
    const bool closeHovered = m_HoveredIndex == -3;

    if (backHovered) {
        QPainterPath bp;
        bp.addRoundedRect(QRectF(6, 4, cw - m_TitleHeight - 10, m_TitleHeight - 8), 6.0, 6.0);
        p.fillPath(bp, MenuHover);
    }

    const QRect closeRect(cw - m_TitleHeight, 0, m_TitleHeight, m_TitleHeight);
    if (closeHovered) {
        QPainterPath cp;
        cp.addRoundedRect(closeRect.adjusted(4, 4, -4, -4), 6.0, 6.0);
        p.fillPath(cp, MenuDanger);
    }

    if (m_CurrentLevel == 0) {
        // UU-style glowing status dot in header
        QColor sigColor = MenuAccent;
        if (m_LiveRttMs > 60) sigColor = MenuDanger;
        else if (m_LiveRttMs >= 25) sigColor = QColor("#FBBF24");

        p.setPen(Qt::NoPen);
        p.setBrush(sigColor);
        p.drawEllipse(QPointF(textPad + 4, titleH / 2.0), 4.0, 4.0);
        p.setBrush(Qt::NoBrush);

        // Live telemetry pill in header right side
        if (m_LiveRttMs > 0 || m_LiveFps > 0) {
            const QString badgeText = QStringLiteral("%1ms · %2 FPS")
                    .arg(qMax(1, m_LiveRttMs))
                    .arg(m_LiveFps > 0 ? m_LiveFps : m_StreamFps);
            QFont badgeFont = m_DetailFont;
            badgeFont.setPixelSize(11);
            badgeFont.setWeight(QFont::DemiBold);
            p.setFont(badgeFont);
            const int bw = QFontMetrics(badgeFont).horizontalAdvance(badgeText) + 16;
            const QRectF badgeRect(cw - m_TitleHeight - bw - 4, (titleH - 20) / 2.0, bw, 20);
            QPainterPath bp;
            bp.addRoundedRect(badgeRect, 10.0, 10.0);
            p.fillPath(bp, QColor(sigColor.red(), sigColor.green(), sigColor.blue(), 32));
            p.setPen(QPen(QColor(sigColor.red(), sigColor.green(), sigColor.blue(), 110), 1.0));
            p.drawPath(bp);
            p.setPen(sigColor);
            p.drawText(badgeRect, Qt::AlignCenter, badgeText);
        }
    }

    QFont headerFont = m_LabelFont;
    headerFont.setPointSize(10);
    headerFont.setWeight(QFont::DemiBold);
    p.setFont(headerFont);
    p.setPen(backHovered ? MenuAccent : MenuText);
    const int backWidth = m_CurrentLevel > 0 ? 24 : 14;
    if (m_CurrentLevel > 0) {
        drawIcon(QStringLiteral("tb-back"), QRect(textPad - 2, (titleH - 18) / 2, 18, 18));
    }
    QRect titleRect(textPad + backWidth, 0, cw - textPad - backWidth - m_TitleHeight, titleH);
    p.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, level.title);
    drawIcon(QStringLiteral("menu-close"),
             QRect(closeRect.center().x() - 8, closeRect.center().y() - 8, 16, 16));

    // Apply content offset for level navigation animation
    if (m_ContentSlideAnim->state() != QAbstractAnimation::Running) {
        m_ContentOffset = 0;
    }
    p.save();
    if (m_ContentOffset != 0) {
        p.translate(m_ContentOffset, 0);
    }

    // --- Level 0: UU远程风格顶部核心四宫格快捷栏 + 画质档位一键胶囊条 ---
    if (m_CurrentLevel == 0) {
        struct QuickTileVisual {
            QString iconName;
            QString glyphFallback;
            QString title;
            bool active;
            bool primaryAccent;
            bool dangerHover;
        };
        const QuickTileVisual tiles[5] = {
            {
                m_IsFullscreen ? QString() : QStringLiteral("cat-display"),
                m_IsFullscreen ? QString::fromUtf8("↙") : QString::fromUtf8("⛶"),
                m_IsFullscreen ? uiText("退回窗口", tr("Windowed")) : uiText("进入全屏", tr("Fullscreen")),
                m_IsFullscreen,
                m_IsFullscreen,
                false
            },
            {
                QStringLiteral("menu-position"),
                QString(),
                uiText("小窗置顶", tr("Pin Top")),
                m_AlwaysOnTop,
                false,
                false
            },
            {
                QString(),
                QStringLiteral("EYE"),
                uiText("只看防触", tr("View Lock")),
                m_ViewOnlyMode,
                false,
                false
            },
            {
                QStringLiteral("cat-input"),
                QString(),
                !m_AbsoluteMouse ? uiText("释放鼠标", tr("Free")) : uiText("游戏鼠标", tr("Game")),
                !m_AbsoluteMouse,
                false,
                false
            },
            {
                QString(),
                QStringLiteral("CAM"),
                uiText("画面截图", tr("Capture")),
                false,
                false,
                false
            }
        };

        QFont glyphFont = m_LabelFont;
        glyphFont.setPixelSize(15);
        glyphFont.setWeight(QFont::Bold);

        QFont tileLabelFont = m_LabelFont;
        tileLabelFont.setPixelSize(11);
        tileLabelFont.setWeight(QFont::DemiBold);

        for (int t = 0; t < 5; ++t) {
            const QRect trRect = quickTileRect(t, cw);
            const bool hovered = (m_HoveredIndex == -10 - t);
            QPainterPath tp;
            tp.addRoundedRect(QRectF(trRect), 8.0, 8.0);

            QColor bg = MenuCardBg;
            QColor border = MenuLine;
            QColor fg = MenuText;

            if (tiles[t].primaryAccent) {
                bg = hovered ? QColor(45, 212, 191, 76) : QColor(45, 212, 191, 44);
                border = MenuAccent;
                fg = QColor("#99F6E4");
            } else if (tiles[t].active) {
                bg = hovered ? QColor(45, 212, 191, 56) : MenuAccentSoft;
                border = MenuAccent;
                fg = MenuAccent;
            } else if (hovered && tiles[t].dangerHover) {
                bg = QColor(251, 113, 133, 45);
                border = MenuDanger;
                fg = QColor("#FDA4AF");
            } else if (hovered) {
                bg = MenuHover;
                border = QColor("#475569");
            }

            p.fillPath(tp, bg);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(border, tiles[t].primaryAccent ? 1.4 : 1.0));
            p.drawPath(tp);

            if (!tiles[t].iconName.isEmpty()) {
                drawIcon(tiles[t].iconName,
                         QRect(trRect.center().x() - 9, trRect.y() + 6, 18, 18),
                         (tiles[t].primaryAccent || tiles[t].active || hovered) ? 1.0 : 0.85);
            } else if (tiles[t].glyphFallback == QStringLiteral("EYE")) {
                const qreal cx = trRect.center().x() + 0.5;
                const qreal cy = trRect.y() + 15.0;
                const QColor ic = (tiles[t].active || hovered) ? fg : MenuText;
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(ic, 1.5));
                QPainterPath eye;
                eye.moveTo(cx - 7.5, cy);
                eye.quadTo(cx, cy - 5.8, cx + 7.5, cy);
                eye.quadTo(cx, cy + 5.8, cx - 7.5, cy);
                p.drawPath(eye);
                p.setPen(Qt::NoPen);
                p.setBrush(ic);
                p.drawEllipse(QPointF(cx, cy), 2.3, 2.3);
                p.setBrush(Qt::NoBrush);
            } else if (tiles[t].glyphFallback == QStringLiteral("CAM")) {
                const qreal cx = trRect.center().x() + 0.5;
                const qreal cy = trRect.y() + 15.5;
                const QColor ic = hovered ? MenuAccent : MenuText;
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(ic, 1.4));
                QPainterPath cam;
                cam.addRoundedRect(QRectF(cx - 7.5, cy - 5.0, 15.0, 10.5), 2.2, 2.2);
                p.drawPath(cam);
                p.drawLine(QPointF(cx - 3.0, cy - 6.8), QPointF(cx + 3.0, cy - 6.8));
                p.drawEllipse(QPointF(cx, cy + 0.3), 2.8, 2.8);
            } else {
                p.setFont(glyphFont);
                p.setPen(fg);
                p.drawText(QRect(trRect.x(), trRect.y() + 4, trRect.width(), 22),
                           Qt::AlignCenter, tiles[t].glyphFallback);
            }

            p.setFont(tileLabelFont);
            p.setPen(tiles[t].primaryAccent || tiles[t].active ? fg : (hovered ? MenuText : MenuDim));
            p.drawText(QRect(trRect.x(), trRect.y() + 27, trRect.width(), 22),
                       Qt::AlignCenter, tiles[t].title);
        }

        // 画质档位一键胶囊条（省流 / 高清 / 超清 / 蓝光 / 原画）
        const int activeChip = activeQualityChipIndex();
        QFont chipFont = m_LabelFont;
        chipFont.setPixelSize(11);
        chipFont.setWeight(QFont::DemiBold);
        p.setFont(chipFont);

        for (int c = 0; c < 5; ++c) {
            const QRect cr = qualityChipRect(c, cw);
            const bool hovered = (m_HoveredIndex == -20 - c);
            const bool active = (c == activeChip);
            QPainterPath cp;
            cp.addRoundedRect(QRectF(cr), cr.height() / 2.0, cr.height() / 2.0);

            if (active) {
                p.fillPath(cp, MenuAccent);
                p.setPen(QColor("#0F172A"));
            } else {
                p.fillPath(cp, hovered ? MenuHover : MenuCardBg);
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(hovered ? MenuAccent : MenuLine, 1.0));
                p.drawPath(cp);
                p.setPen(hovered ? MenuText : MenuDim);
            }
            const QString chipText = isChineseLocale()
                    ? QString::fromUtf8(kQualityChips[c].zhName)
                    : QString::fromUtf8(kQualityChips[c].enName);
            p.drawText(cr, Qt::AlignCenter, chipText);
        }

        // Subtle divider below QualityBar
        p.setPen(QPen(MenuLine, 1.0));
        const int barBottomY = m_TitleHeight + kQuickBarHeight + kQualityBarHeight;
        p.drawLine(12, barBottomY, cw - 12, barBottomY);
    }

    const auto& items = level.items;
    int contentTop = itemsTopOffset();

    auto iconForItem = [](const MenuItem& item) -> QString {
        if (item.type == MenuItemType::Slider) {
            return QStringLiteral("menu-bitrate");
        }
        if (item.type == MenuItemType::SubMenu) {
            switch (item.targetLevel) {
            case 1: return QStringLiteral("tb-settings");
            case 2: return QStringLiteral("menu-bitrate");
            case 3: return QStringLiteral("menu-position");
            case 4: return QStringLiteral("cat-input");
            case 5: return QStringLiteral("cat-peripherals");
            case 6: return QStringLiteral("cat-display");
            case 7: return QStringLiteral("cat-ui");
            case 8: return QStringLiteral("menu-position");
            case 9: return QStringLiteral("cat-host");
            }
        }
        switch (item.action) {
        case MenuAction::ToggleFullScreen:
        case MenuAction::ExitFullScreenToWindowed: return QStringLiteral("cat-display");
        case MenuAction::ToggleMacCmdShortcuts: return QStringLiteral("cat-input");
        case MenuAction::CaptureStreamScreenshot: return QStringLiteral("cat-ui");
        case MenuAction::ShowHostFiles: return QStringLiteral("menu-files");
        case MenuAction::ToggleClientAudio: return QStringLiteral("cat-audio");
        case MenuAction::ToggleMicrophone: return QStringLiteral("menu-microphone");
        case MenuAction::ToggleGamepadMouse: return QStringLiteral("cat-gamepad");
        case MenuAction::Quit:
        case MenuAction::QuitAndExit: return QStringLiteral("menu-close");
#ifdef MOONLIGHT_ENABLE_FUNCTION_TESTS
        case MenuAction::OpenStylusReplayPanel: return QStringLiteral("tb-settings");
#endif
        default: return {};
        }
    };

    // Icon column: only on top-level menu
    bool hasIcons = (m_CurrentLevel == 0);
    int iconW = hasIcons ? m_IconAreaWidth : 0;
    int labelX = textPad + iconW;

    for (int i = 0; i < (int)items.size(); i++) {
        int itemY = contentTop + i * m_ItemHeight;
        const auto& item = items[i];

        // Rounded hover card
        if (i == m_HoveredIndex && item.enabled) {
            QPainterPath rowPath;
            rowPath.addRoundedRect(QRectF(6, itemY + 2, cw - 12, m_ItemHeight - 4), 7.0, 7.0);
            p.fillPath(rowPath, MenuHover);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(45, 212, 191, 130), 1.0));
            p.drawPath(rowPath);
        }
        const bool activationPrompt =
            m_RemoteUsbNeedsActivation &&
            ((m_CurrentLevel == 0 && item.type == MenuItemType::SubMenu && item.targetLevel == 5) ||
             (m_CurrentLevel == 5 && item.action == MenuAction::SelectRemoteUsbDevice &&
              item.enabled));
        if (activationPrompt) {
            p.fillRect(QRect(6, itemY + 6, 3, m_ItemHeight - 12), MenuAccent);
        }

        if (hasIcons && item.type != MenuItemType::Slider) {
            drawIcon(iconForItem(item),
                     QRect(textPad, itemY + (m_ItemHeight - 18) / 2, 18, 18),
                     item.enabled ? (i == m_HoveredIndex ? 1.0 : 0.85) : 0.4);
        }

        // --- SubMenu item ---
        if (item.type == MenuItemType::SubMenu) {
            p.setFont(m_LabelFont);
            p.setPen(activationPrompt ? MenuAccent : item.enabled ? MenuText : MenuFaint);
            QRect lr(labelX, itemY, cw - labelX - 36, m_ItemHeight);
            p.drawText(lr, Qt::AlignLeft | Qt::AlignVCenter, item.label);

            if (!item.detail.isEmpty()) {
                p.setFont(m_DetailFont);
                p.setPen(activationPrompt ? MenuAccent : MenuDim);
                QRect dr(cw / 2 - 10, itemY, cw / 2 - textPad - 10, m_ItemHeight);
                p.drawText(dr, Qt::AlignRight | Qt::AlignVCenter, item.detail);
            }

            drawIcon(QStringLiteral("menu-next"),
                     QRect(cw - textPad - 15, itemY + (m_ItemHeight - 15) / 2, 15, 15), 0.85);
        }
        // --- Toggle item ---
        else if (item.type == MenuItemType::Toggle) {
            p.setFont(m_LabelFont);
            p.setPen(item.enabled ? MenuText : MenuFaint);
            QRect lr(labelX, itemY, cw - labelX - 52, m_ItemHeight);
            p.drawText(lr, Qt::AlignLeft | Qt::AlignVCenter, item.label);

            // Smooth pill switch matching UU远程
            const int trackW = 38, trackH = 20;
            const int trackX = cw - textPad - trackW;
            const int trackY = itemY + (m_ItemHeight - trackH) / 2;
            QPainterPath switchTrack;
            switchTrack.addRoundedRect(QRectF(trackX, trackY, trackW, trackH), 10.0, 10.0);
            p.fillPath(switchTrack, item.toggleState ? MenuAccent : MenuCardBg);
            if (!item.toggleState) {
                p.setPen(QPen(MenuLine, 1.0));
                p.drawPath(switchTrack);
            }
            p.setPen(Qt::NoPen);
            p.setBrush(item.toggleState ? QColor("#0F172A") : MenuDim);
            const qreal knobX = item.toggleState ? (trackX + trackW - 10.0) : (trackX + 10.0);
            p.drawEllipse(QPointF(knobX, trackY + trackH / 2.0), 7.0, 7.0);
            p.setBrush(Qt::NoBrush);
        }
        // --- Slider item (bitrate scrubber) ---
        else if (item.type == MenuItemType::Slider) {
            const SliderRowRects r = sliderRowRects(cw, itemY);
            const bool sliderFocused = i == m_HoveredIndex && item.enabled;

            p.setFont(m_LabelFont);
            p.setPen(sliderFocused ? MenuAccent : MenuText);
            p.drawText(r.value, Qt::AlignLeft | Qt::AlignVCenter,
                       formatBitrateKbps(m_BitrateKbps));

            QPainterPath trackBg;
            trackBg.addRoundedRect(QRectF(r.track), 3.0, 3.0);
            p.fillPath(trackBg, MenuCardBg);
            const double frac = bitrateFraction();
            const int fillW = qRound(r.track.width() * frac);
            if (fillW > 0) {
                QPainterPath fillPath;
                fillPath.addRoundedRect(QRectF(r.track.x(), r.track.y(), fillW, r.track.height()), 3.0, 3.0);
                p.fillPath(fillPath, MenuAccent);
            }
            const qreal knobCx = qBound<qreal>(r.track.x(), r.track.x() + fillW, r.track.right());
            p.setPen(QPen(QColor("#0F172A"), 1.5));
            p.setBrush(m_SliderDragging ? MenuAccent : MenuText);
            p.drawEllipse(QPointF(knobCx, itemY + m_ItemHeight / 2.0), 6.5, 6.5);
            p.setBrush(Qt::NoBrush);

            const QRect zones[] = { r.minus, r.plus };
            const SliderZone zoneIds[] = { SliderZone::Minus, SliderZone::Plus };
            const QString glyphs[] = { QStringLiteral("-"), QStringLiteral("+") };
            for (int z = 0; z < 2; z++) {
                const bool hot = sliderFocused && m_SliderHotZone == zoneIds[z];
                const bool pressed = m_SliderPressedZone == zoneIds[z];
                QPainterPath zp;
                zp.addRoundedRect(QRectF(zones[z]), 5.0, 5.0);
                p.fillPath(zp, pressed ? MenuAccent : (hot ? MenuHover : MenuCardBg));
                p.setPen(QPen(pressed ? MenuAccent : MenuLine, 1.0));
                p.drawPath(zp);
                p.setFont(m_LabelFont);
                p.setPen(pressed ? QColor("#0F172A") : (hot ? MenuText : MenuDim));
                p.drawText(zones[z], Qt::AlignCenter, glyphs[z]);
            }
        }
        // --- Action item ---
        else if (item.type == MenuItemType::Action) {
            const bool isDisconnectRow = (item.action == MenuAction::Quit ||
                                          item.action == MenuAction::QuitAndExit);
            p.setFont(m_LabelFont);
            const int labelAdv = QFontMetrics(m_LabelFont).horizontalAdvance(item.label);
            const int detailAdv = item.detail.isEmpty()
                    ? 0
                    : QFontMetrics(m_DetailFont).horizontalAdvance(item.detail);
            const int availRowW = cw - labelX - textPad;
            const bool fitsSingleLine = item.detail.isEmpty() ||
                                        (labelAdv + detailAdv + 16 <= availRowW);

            p.setPen(!item.enabled
                     ? MenuFaint
                     : (isDisconnectRow && i == m_HoveredIndex ? QColor("#FDA4AF") : MenuText));

            if (!fitsSingleLine) {
                int topH = qRound(m_ItemHeight * 0.56);
                QRect lb(labelX, itemY + 1, availRowW, topH);
                p.drawText(lb, Qt::AlignLeft | Qt::AlignBottom, item.label);

                p.setFont(m_DetailFont);
                p.setPen(activationPrompt ? MenuAccent : (item.enabled ? MenuDim : MenuFaint));
                QRect sr(labelX, itemY + topH, availRowW, m_ItemHeight - topH - 2);
                p.drawText(sr, Qt::AlignLeft | Qt::AlignTop, item.detail);
            } else {
                QRect lr(labelX, itemY,
                         availRowW - (detailAdv > 0 ? detailAdv + 10 : 0),
                         m_ItemHeight);
                p.drawText(lr, Qt::AlignLeft | Qt::AlignVCenter, item.label);

                if (!item.detail.isEmpty()) {
                    const bool isCheck = (item.detail.length() <= 3);
                    p.setFont(isCheck ? m_LabelFont : m_DetailFont);
                    p.setPen(isCheck ? MenuAccent : (activationPrompt ? MenuAccent : (item.enabled ? MenuDim : MenuFaint)));
                    QRect cr(cw - textPad - detailAdv - 6, itemY, detailAdv + 6, m_ItemHeight);
                    p.drawText(cr, Qt::AlignRight | Qt::AlignVCenter, item.detail);
                }
            }
        }
        // --- Back item (fallback, normally handled by title bar) ---
        else if (item.type == MenuItemType::Back) {
            p.setFont(m_DetailFont);
            p.setPen(MenuDim);
            QRect lr(labelX, itemY, cw - labelX - textPad, m_ItemHeight);
            p.drawText(lr, Qt::AlignLeft | Qt::AlignVCenter, item.label);
        }

        // Group separator — only where explicitly flagged
        if (item.separatorAfter && i < (int)items.size() - 1) {
            p.setPen(QPen(MenuLine, 1));
            int sepY = itemY + m_ItemHeight - 1;
            p.drawLine(labelX, sepY, cw - textPad, sepY);
        }
    }

    // Gamepad hint bar: pad-only players get the menu bindings on screen
    // instead of having to know them. Faces follow the controller style
    // (PS: ✕ Select / ○ Back; Nintendo: B Select / A Back), compensated for
    // swapFaceButtons so the hint names the physical button to press.
    if (m_HasGamepads) {
        const int hintTop = ch - m_Padding - kGamepadHintBarHeight;
        p.setPen(QPen(MenuLine, 1));
        p.drawLine(textPad, hintTop, cw - textPad, hintTop);
        p.setFont(m_DetailFont);
        p.setPen(MenuDim);
        const QString hint = QStringLiteral("\xe2\x86\x91\xe2\x86\x93 ") + tr("Move") +
                             QStringLiteral("      ") +
                             gamepadFaceButtonGlyph(m_GamepadUiStyle, m_SwapFaceButtons ? 1 : 0) +
                             QStringLiteral(" ") + tr("Select") + QStringLiteral("      ") +
                             gamepadFaceButtonGlyph(m_GamepadUiStyle, m_SwapFaceButtons ? 0 : 1) +
                             QStringLiteral(" ") + tr("Back");
        p.drawText(QRect(textPad, hintTop + 1, cw - textPad * 2, kGamepadHintBarHeight - 1),
                   Qt::AlignLeft | Qt::AlignVCenter, hint);
    }

    p.restore();  // content offset
    p.restore();  // shadow margin translate
}

// ---------------------------------------------------------------------------
// Mouse input
// ---------------------------------------------------------------------------

void OverlayMenuPanel::mouseMoveEvent(QMouseEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPoint pos = event->position().toPoint();
#else
    const QPoint pos = event->pos();
#endif

    if (m_SliderDragging) {
        // Keep scrubbing even when the pointer leaves the panel (mouse grab).
        const auto& items = m_MenuLevels[m_CurrentLevel].items;
        for (int i = 0; i < (int)items.size(); i++) {
            if (items[i].type != MenuItemType::Slider) continue;
            const int itemY = itemsTopOffset() + i * m_ItemHeight;
            const SliderRowRects r = sliderRowRects(width() - 2 * m_ShadowMargin, itemY);
            const double frac = (pos.x() - m_ShadowMargin - r.track.x())
                                    / double(r.track.width());
            setBitrateFromFraction(frac);
            break;
        }
        return;
    }

    const int newIdx = itemAtPos(pos);
    const SliderZone hotZone = sliderZoneAt(pos, newIdx);
    if (newIdx != m_HoveredIndex || hotZone != m_SliderHotZone) {
        m_HoveredIndex = newIdx;
        m_SliderHotZone = hotZone;
        const bool clickable = (m_HoveredIndex >= 0 || m_HoveredIndex == -2 || m_HoveredIndex == -3 ||
                                (m_HoveredIndex <= -10 && m_HoveredIndex >= -24));
        setCursor(clickable ? Qt::PointingHandCursor : Qt::ArrowCursor);
        forceRepaint();
    }
}

void OverlayMenuPanel::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) return;
    beginInteraction();

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QPoint pos = event->position().toPoint();
#else
    const QPoint pos = event->pos();
#endif
    int idx = itemAtPos(pos);

    if (idx == -3) {
        closeMenu();
        return;
    }

    // Title bar click → navigate back
    if (idx == -2) {
        navigateToLevel(0);
        return;
    }

    if (idx <= -10 && idx >= -14) {
        triggerQuickTile(-10 - idx);
        return;
    }

    if (idx <= -20 && idx >= -24) {
        triggerQualityChip(-20 - idx);
        return;
    }

    if (idx < 0) return;

    const auto& items = m_MenuLevels[m_CurrentLevel].items;
    if (idx >= (int)items.size() || !items[idx].enabled) return;

    const auto& item = items[idx];

    switch (item.type) {
    case MenuItemType::Back:
        navigateToLevel(0);
        break;

    case MenuItemType::SubMenu:
        navigateToLevel(item.targetLevel);
        break;

    case MenuItemType::Action:
        if (item.action == MenuAction::SetBitrate) {
            selectBitratePreset(item);
            break;
        }
        dispatchActionItem(item);
        break;

    case MenuItemType::Slider:
    {
        const SliderZone zone = sliderZoneAt(pos, idx);
        m_SliderPressedZone = zone;
        m_SliderHotZone = zone;
        if (zone == SliderZone::Minus) {
            adjustBitrateStep(-1, 1);
        }
        else if (zone == SliderZone::Plus) {
            adjustBitrateStep(1, 1);
        }
        else if (zone == SliderZone::Track) {
            const int itemY = itemsTopOffset() + idx * m_ItemHeight;
            const SliderRowRects r = sliderRowRects(width() - 2 * m_ShadowMargin, itemY);
            m_SliderDragging = true;
            setMouseGrabEnabled(true);
            const double frac = (pos.x() - m_ShadowMargin - r.track.x())
                                    / double(r.track.width());
            setBitrateFromFraction(frac);
        }
        forceRepaint();
        break;
    }

    case MenuItemType::Toggle:
    {
        // Toggle visual state and dispatch
        auto& mutableItem = m_MenuLevels[m_CurrentLevel].items[idx];
        mutableItem.toggleState = !mutableItem.toggleState;
        forceRepaint();
        if (m_ActionCallback) {
            m_ActionCallback(item.action);
        }
        break;
    }
    }
}

void OverlayMenuPanel::mouseReleaseEvent(QMouseEvent* event)
{
    Q_UNUSED(event);
    if (!m_SliderDragging && m_SliderPressedZone == SliderZone::None) return;

    if (m_SliderDragging) {
        m_SliderDragging = false;
        setMouseGrabEnabled(false);
    }
    m_SliderPressedZone = SliderZone::None;
    m_SliderHotZone = SliderZone::None;
    // The commit timer keeps running; the value lands once the pointer idles.
    forceRepaint();
}

void OverlayMenuPanel::wheelEvent(QWheelEvent* event)
{
    if (!m_Visible) {
        event->ignore();
        return;
    }

    // QWheelEvent::pos() is unavailable on the SteamLink Qt 5.14 build;
    // position() exists everywhere from 5.14 on.
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    const QPoint pos = event->position().toPoint();
#else
    const QPoint pos = event->pos();
#endif
    const int idx = itemAtPos(pos);
    if (idx < 0 || idx >= (int)m_MenuLevels[m_CurrentLevel].items.size()
            || m_MenuLevels[m_CurrentLevel].items[idx].type != MenuItemType::Slider) {
        // Don't carry a partial notch into a later scrub session.
        m_WheelAccum = 0;
        event->ignore();
        return;
    }

    // Wheeling the scrubber counts as interaction; don't race the leave timer.
    beginInteraction();

    // Accumulate high-resolution wheel deltas; one notch = one fine step.
    m_WheelAccum += event->angleDelta().y() / 120.0;
    int notches = 0;
    while (m_WheelAccum >= 1.0) { notches++; m_WheelAccum -= 1.0; }
    while (m_WheelAccum <= -1.0) { notches--; m_WheelAccum += 1.0; }
    if (notches != 0) {
        adjustBitrateStep(notches > 0 ? 1 : -1, qAbs(notches));
    }
    event->accept();
}

// ---------------------------------------------------------------------------
// Gamepad navigation
// ---------------------------------------------------------------------------

void OverlayMenuPanel::gamepadMoveUp()
{
    if (!m_Visible) return;
    beginInteraction();
    const auto& items = m_MenuLevels[m_CurrentLevel].items;
    if (items.empty()) return;

    if (m_HoveredIndex <= 0) {
        // Wrap to last item, or move to title bar if on sub-level
        if (m_CurrentLevel > 0 && m_HoveredIndex == 0) {
            m_HoveredIndex = -2; // title bar (back button)
        } else {
            m_HoveredIndex = (int)items.size() - 1;
        }
    } else {
        m_HoveredIndex--;
    }
    // Skip disabled items
    if (m_HoveredIndex >= 0 && !items[m_HoveredIndex].enabled) {
        gamepadMoveUp();
        return;
    }
    forceRepaint();
}

void OverlayMenuPanel::gamepadMoveDown()
{
    if (!m_Visible) return;
    beginInteraction();
    const auto& items = m_MenuLevels[m_CurrentLevel].items;
    if (items.empty()) return;

    if (m_HoveredIndex == -2) {
        // From title bar, move to first item
        m_HoveredIndex = 0;
    } else if (m_HoveredIndex < 0 || m_HoveredIndex >= (int)items.size() - 1) {
        // Wrap to title bar on sub-level, or to first item on top level
        if (m_CurrentLevel > 0) {
            m_HoveredIndex = -2;
        } else {
            m_HoveredIndex = 0;
        }
    } else {
        m_HoveredIndex++;
    }
    // Skip disabled items
    if (m_HoveredIndex >= 0 && !items[m_HoveredIndex].enabled) {
        gamepadMoveDown();
        return;
    }
    forceRepaint();
}

void OverlayMenuPanel::gamepadSelect()
{
    if (!m_Visible) return;

    // Title bar → back
    if (m_HoveredIndex == -2) {
        navigateToLevel(0);
        return;
    }

    if (m_HoveredIndex < 0) return;

    const auto& items = m_MenuLevels[m_CurrentLevel].items;
    if (m_HoveredIndex >= (int)items.size() || !items[m_HoveredIndex].enabled) return;

    const auto& item = items[m_HoveredIndex];

    switch (item.type) {
    case MenuItemType::Back:
        navigateToLevel(0);
        break;
    case MenuItemType::SubMenu:
        navigateToLevel(item.targetLevel);
        break;
    case MenuItemType::Action:
        if (item.action == MenuAction::SetBitrate) {
            selectBitratePreset(item);
            break;
        }
        dispatchActionItem(item);
        break;
    case MenuItemType::Slider:
        // A confirms — flush a pending scrub immediately.
        commitBitrateNow();
        break;
    case MenuItemType::Toggle:
    {
        auto& mutableItem = m_MenuLevels[m_CurrentLevel].items[m_HoveredIndex];
        mutableItem.toggleState = !mutableItem.toggleState;
        forceRepaint();
        if (m_ActionCallback) {
            m_ActionCallback(item.action);
        }
        break;
    }
    }
}

void OverlayMenuPanel::gamepadBack()
{
    if (!m_Visible) return;

    if (m_CurrentLevel > 0) {
        navigateToLevel(0);
    } else {
        closeMenu();
    }
}

bool OverlayMenuPanel::event(QEvent* ev)
{
    if (ev->type() == QEvent::Enter && OverlayWindowPolicy::usesParentCoordinates(m_WindowMode)) {
        m_LeaveTimer.stop();
    }
    if (ev->type() == QEvent::Leave) {
        if (m_Visible && m_CloseWhenPointerOutside) {
            // During the grace period, defer the outside check instead of
            // dropping the Leave event. Otherwise, leaving the panel quickly
            // after it opens would keep it visible until the cursor entered
            // and left the panel again.
            schedulePointerOutsideCheck();
        }
        return true;
    }
    return QRasterWindow::event(ev);
}
