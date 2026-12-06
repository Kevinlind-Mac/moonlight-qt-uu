#pragma once

#include <QPointer>
#include <QWindow>
#include <array>
#include <vector>

struct SDL_Window;
Q_FORWARD_DECLARE_OBJC_CLASS(NSWindow);

// Used on the GUI/SDL thread to keep Qt stream overlays attached to the active
// Cocoa stream window across normal desktop Spaces and macOS Fullscreen Spaces.
class MacStreamOverlays final : public QObject
{
public:
    ~MacStreamOverlays() override;
    void setOverlayWindows(QWindow* button, QWindow* panel, QWindow* toast);
    void setStreamWindow(NSWindow* window);
    void attachToSdlWindow(SDL_Window* sdlWindow);
    void reattachAll();

    static bool isSdlWindowNativeFullScreen(SDL_Window* sdlWindow);
    static bool exitSdlWindowNativeFullScreen(SDL_Window* sdlWindow);
    static void setSdlWindowAlwaysOnTop(SDL_Window* sdlWindow, bool onTop);
    static void setSdlWindowAlpha(SDL_Window* sdlWindow, double alpha);

private:
    struct Overlay
    {
        QPointer<QWindow> window;
        NSWindow* native = nullptr;
        NSWindow* originalParent = nullptr;
        qintptr originalLevel = 0;
        quintptr originalBehavior = 0;
    };

    void attach(Overlay& overlay);
    static void detach(Overlay& overlay, NSWindow* stream);
    void clearStreamObservers();
    bool eventFilter(QObject* object, QEvent* event) override;

    std::array<Overlay, 3> m_Overlays;
    NSWindow* m_Stream = nullptr;
    std::vector<void*> m_ObserverTokens;
};
