#import <AppKit/AppKit.h>

#include "macstreamoverlays.h"

#include <SDL.h>
#include <SDL_syswm.h>

#include <QPlatformSurfaceEvent>
#include <algorithm>
#include <utility>

namespace {
NSWindow* cocoaWindowForSdlWindow(SDL_Window* sdlWindow)
{
    if (!sdlWindow) {
        return nil;
    }
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(sdlWindow, &info) || info.subsystem != SDL_SYSWM_COCOA) {
        return nil;
    }
    return info.info.cocoa.window;
}
} // namespace

void MacStreamOverlays::detach(Overlay& overlay, NSWindow* stream)
{
    if (overlay.native == nil) {
        return;
    }

    if (overlay.native.parentWindow == stream) {
        [stream removeChildWindow:overlay.native];
    }
    overlay.native.collectionBehavior = overlay.originalBehavior;
    overlay.native.level = overlay.originalLevel;
    if (overlay.originalParent && !overlay.native.parentWindow) {
        [overlay.originalParent addChildWindow:overlay.native ordered:NSWindowAbove];
    }
    [overlay.originalParent release];
    [overlay.native release];
    overlay.originalParent = nil;
    overlay.native = nil;
}

void MacStreamOverlays::attach(Overlay& overlay)
{
    if (!m_Stream || !overlay.window || !overlay.window->handle()) {
        return;
    }

    NSView* view = reinterpret_cast<NSView*>(overlay.window->winId());
    NSWindow* native = view ? view.window : nil;
    if (!native) {
        return;
    }
    if (overlay.native != native) {
        detach(overlay, m_Stream);
        overlay.native = [native retain];
        overlay.originalParent = [native.parentWindow retain];
        overlay.originalLevel = native.level;
        overlay.originalBehavior = native.collectionBehavior;
    }

    // Qt tools normally float independently. Keep them with the stream's
    // Space (including native macOS Fullscreen Spaces!) and let child ordering
    // place them immediately above its Metal/Vulkan/VideoToolbox surface.
    const NSWindowCollectionBehavior behavior =
        (overlay.originalBehavior & ~(NSWindowCollectionBehaviorCanJoinAllSpaces |
                                      NSWindowCollectionBehaviorMoveToActiveSpace |
                                      NSWindowCollectionBehaviorFullScreenPrimary |
                                      NSWindowCollectionBehaviorFullScreenNone)) |
        NSWindowCollectionBehaviorFullScreenAuxiliary;
    if (native.collectionBehavior != behavior) {
        native.collectionBehavior = behavior;
    }
    const NSWindowLevel desiredLevel = std::max<NSWindowLevel>(m_Stream.level, NSFloatingWindowLevel);
    if (native.level != desiredLevel) {
        native.level = desiredLevel;
    }
    if (native.parentWindow != m_Stream) {
        [native.parentWindow removeChildWindow:native];
        [m_Stream addChildWindow:native ordered:NSWindowAbove];
    } else {
        // Re-assert ordering above Metal/VideoToolbox sublayers after Space switches
        [m_Stream addChildWindow:native ordered:NSWindowAbove];
    }
    native.ignoresMouseEvents = NO;
}

void MacStreamOverlays::reattachAll()
{
    if (!m_Stream) {
        return;
    }
    for (auto& overlay : m_Overlays) {
        if (overlay.window && overlay.window->isVisible()) {
            attach(overlay);
        }
    }
}

void MacStreamOverlays::clearStreamObservers()
{
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    for (void* rawToken : m_ObserverTokens) {
        id token = reinterpret_cast<id>(rawToken);
        [center removeObserver:token];
        [token release];
    }
    m_ObserverTokens.clear();
}

bool MacStreamOverlays::eventFilter(QObject* object, QEvent* event)
{
    for (Overlay& overlay : m_Overlays) {
        if (overlay.window != object) {
            continue;
        }
        if (event->type() == QEvent::Hide ||
            (event->type() == QEvent::PlatformSurface &&
             static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
                 QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)) {
            detach(overlay, m_Stream);
        } else if (event->type() == QEvent::Show ||
                   (event->type() == QEvent::Expose && overlay.window->isVisible())) {
            attach(overlay);
        }
        break;
    }
    return false;
}

MacStreamOverlays::~MacStreamOverlays()
{
    setStreamWindow(nil);
}

void MacStreamOverlays::setOverlayWindows(QWindow* button, QWindow* panel, QWindow* toast)
{
    const std::array<QWindow*, 3> windows = { button, panel, toast };
    for (size_t i = 0; i < windows.size(); ++i) {
        auto& overlay = m_Overlays[i];
        if (overlay.window == windows[i]) {
            continue;
        }
        detach(overlay, m_Stream);
        if (overlay.window) {
            overlay.window->removeEventFilter(this);
        }
        overlay.window = windows[i];
        if (overlay.window) {
            overlay.window->installEventFilter(this);
            if (overlay.window->isVisible()) {
                attach(overlay);
            }
        }
    }
}

void MacStreamOverlays::setStreamWindow(NSWindow* window)
{
    if (m_Stream == window) {
        reattachAll();
        return;
    }
    clearStreamObservers();
    NSWindow* previousStream = std::exchange(m_Stream, nil);
    for (auto& overlay : m_Overlays) {
        detach(overlay, previousStream);
    }
    [previousStream release];

    m_Stream = [window retain];
    if (m_Stream) {
        if ((m_Stream.styleMask & NSWindowStyleMaskFullScreen) == 0 &&
            (m_Stream.collectionBehavior & NSWindowCollectionBehaviorFullScreenAuxiliary) == 0) {
            m_Stream.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
        }

        NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
        NSArray<NSNotificationName>* names = @[
            NSWindowDidEnterFullScreenNotification,
            NSWindowDidExitFullScreenNotification,
            NSWindowDidBecomeKeyNotification,
            NSWindowDidChangeScreenNotification,
        ];
        for (NSNotificationName name in names) {
            id token = [center addObserverForName:name
                                           object:m_Stream
                                            queue:nil
                                       usingBlock:^(NSNotification*) {
                this->reattachAll();
            }];
            m_ObserverTokens.push_back([token retain]);
        }
        reattachAll();
    }
}

void MacStreamOverlays::attachToSdlWindow(SDL_Window* sdlWindow)
{
    setStreamWindow(cocoaWindowForSdlWindow(sdlWindow));
}

bool MacStreamOverlays::isSdlWindowNativeFullScreen(SDL_Window* sdlWindow)
{
    NSWindow* nsWindow = cocoaWindowForSdlWindow(sdlWindow);
    return nsWindow != nil && (nsWindow.styleMask & NSWindowStyleMaskFullScreen) != 0;
}

bool MacStreamOverlays::exitSdlWindowNativeFullScreen(SDL_Window* sdlWindow)
{
    NSWindow* nsWindow = cocoaWindowForSdlWindow(sdlWindow);
    if (nsWindow == nil) {
        return false;
    }
    if ((nsWindow.styleMask & NSWindowStyleMaskFullScreen) != 0) {
        [nsWindow toggleFullScreen:nil];
        return true;
    }
    return false;
}

void MacStreamOverlays::setSdlWindowAlwaysOnTop(SDL_Window* sdlWindow, bool onTop)
{
    if (!sdlWindow) {
        return;
    }
#if SDL_VERSION_ATLEAST(2, 0, 16)
    SDL_SetWindowAlwaysOnTop(sdlWindow, onTop ? SDL_TRUE : SDL_FALSE);
#endif
    NSWindow* nsWindow = cocoaWindowForSdlWindow(sdlWindow);
    if (nsWindow && (nsWindow.styleMask & NSWindowStyleMaskFullScreen) == 0) {
        nsWindow.level = onTop ? NSFloatingWindowLevel : NSNormalWindowLevel;
    }
}

void MacStreamOverlays::setSdlWindowAlpha(SDL_Window* sdlWindow, double alpha)
{
    if (!sdlWindow) {
        return;
    }
    const double clamped = std::clamp(alpha, 0.35, 1.0);
    SDL_SetWindowOpacity(sdlWindow, static_cast<float>(clamped));
    NSWindow* nsWindow = cocoaWindowForSdlWindow(sdlWindow);
    if (nsWindow) {
        nsWindow.alphaValue = clamped;
    }
}
