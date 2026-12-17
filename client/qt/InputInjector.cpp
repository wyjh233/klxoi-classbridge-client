#include "InputInjector.h"
#include <Qt>
#include <QDebug>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#endif

namespace {
#ifdef Q_OS_WIN
WORD virtualKey(int key) {
    if ((key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9)) return WORD(key);
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return WORD(VK_F1 + key - Qt::Key_F1);
    switch (key) {
    case Qt::Key_Control: return VK_CONTROL;
    case Qt::Key_Shift: return VK_SHIFT;
    case Qt::Key_Alt: return VK_MENU;
    case Qt::Key_Meta: return VK_LWIN;
    case Qt::Key_Escape: return VK_ESCAPE;
    case Qt::Key_Tab: return VK_TAB;
    case Qt::Key_Backspace: return VK_BACK;
    case Qt::Key_Return:
    case Qt::Key_Enter: return VK_RETURN;
    case Qt::Key_Insert: return VK_INSERT;
    case Qt::Key_Delete: return VK_DELETE;
    case Qt::Key_Home: return VK_HOME;
    case Qt::Key_End: return VK_END;
    case Qt::Key_PageUp: return VK_PRIOR;
    case Qt::Key_PageDown: return VK_NEXT;
    case Qt::Key_Left: return VK_LEFT;
    case Qt::Key_Right: return VK_RIGHT;
    case Qt::Key_Up: return VK_UP;
    case Qt::Key_Down: return VK_DOWN;
    case Qt::Key_Space: return VK_SPACE;
    case Qt::Key_CapsLock: return VK_CAPITAL;
    case Qt::Key_Menu: return VK_APPS;
    // 补齐标点符号与 IDE 常用组合键（如 Ctrl+/、Ctrl+-、Ctrl+=、Ctrl+[、Ctrl+]）
    case Qt::Key_Minus:
    case Qt::Key_Underscore: return VK_OEM_MINUS;
    case Qt::Key_Equal:
    case Qt::Key_Plus: return VK_OEM_PLUS;
    case Qt::Key_BracketLeft:
    case Qt::Key_BraceLeft: return VK_OEM_4;
    case Qt::Key_Backslash:
    case Qt::Key_Bar: return VK_OEM_5;
    case Qt::Key_BracketRight:
    case Qt::Key_BraceRight: return VK_OEM_6;
    case Qt::Key_Semicolon:
    case Qt::Key_Colon: return VK_OEM_1;
    case Qt::Key_Apostrophe:
    case Qt::Key_QuoteDbl: return VK_OEM_7;
    case Qt::Key_Comma:
    case Qt::Key_Less: return VK_OEM_COMMA;
    case Qt::Key_Period:
    case Qt::Key_Greater: return VK_OEM_PERIOD;
    case Qt::Key_Slash:
    case Qt::Key_Question: return VK_OEM_2;
    case Qt::Key_QuoteLeft:
    case Qt::Key_AsciiTilde: return VK_OEM_3;
    case Qt::Key_Asterisk: return VK_MULTIPLY;
    default: return 0;
    }
}
void sendKey(quint32 code, bool down) {
    INPUT input{}; input.type = INPUT_KEYBOARD;
    const bool unicode = (code & 0x10000) != 0;
    if (unicode) { input.ki.wScan = WORD(code); input.ki.dwFlags = KEYEVENTF_UNICODE; }
    else {
        input.ki.wVk = WORD(code);
        if (code == VK_LEFT || code == VK_RIGHT || code == VK_UP || code == VK_DOWN || code == VK_HOME || code == VK_END || code == VK_PRIOR || code == VK_NEXT || code == VK_INSERT || code == VK_DELETE)
            input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (!down) input.ki.dwFlags |= KEYEVENTF_KEYUP;
    if (SendInput(1, &input, sizeof(input)) != 1) qWarning() << "考拉熊教学系统: SendInput failed" << GetLastError();
}
#else
Display* display() { static Display* value = XOpenDisplay(nullptr); return value; }
KeySym symbol(int key) {
    if (key >= Qt::Key_A && key <= Qt::Key_Z) return KeySym(key + 32);
    if (key >= 0x20 && key <= 0xff) return KeySym(key);
    if (key >= Qt::Key_F1 && key <= Qt::Key_F35) return XK_F1 + key - Qt::Key_F1;
    switch (key) {
    case Qt::Key_Control: return XK_Control_L; case Qt::Key_Shift: return XK_Shift_L; case Qt::Key_Alt: return XK_Alt_L;
    case Qt::Key_Meta: return XK_Super_L; case Qt::Key_Escape: return XK_Escape; case Qt::Key_Tab: return XK_Tab;
    case Qt::Key_Backspace: return XK_BackSpace; case Qt::Key_Return: case Qt::Key_Enter: return XK_Return;
    case Qt::Key_Insert: return XK_Insert; case Qt::Key_Delete: return XK_Delete; case Qt::Key_Home: return XK_Home;
    case Qt::Key_End: return XK_End; case Qt::Key_PageUp: return XK_Page_Up; case Qt::Key_PageDown: return XK_Page_Down;
    case Qt::Key_Left: return XK_Left; case Qt::Key_Right: return XK_Right; case Qt::Key_Up: return XK_Up; case Qt::Key_Down: return XK_Down;
    case Qt::Key_CapsLock: return XK_Caps_Lock; default: return NoSymbol;
    }
}
void sendKey(quint32 code, bool down) { if (display()) { XTestFakeKeyEvent(display(), code, down, CurrentTime); XFlush(display()); } }
#endif
}

InputInjector::~InputInjector() { releaseAll(); }

void InputInjector::key(int key, quint32 nativeVirtual, const QString& text, bool down, int modifiers) {
    const int trackKey =
#ifdef Q_OS_WIN
        (nativeVirtual > 0 && nativeVirtual < 256) ? (0x20000000 | int(nativeVirtual)) : key;
#else
        key;
#endif
    if (!down) {
        auto codes = m_keys.take(trackKey);
        if (codes.isEmpty() && trackKey != key) {
            codes = m_keys.take(key);
        }
        for (auto code : codes) sendKey(code, false);
        return;
    }
#ifdef Q_OS_WIN
    // 空格键需走 VK_SPACE 以兼容对话框确认与游戏等快捷键；其余可打印字符成对发送避免 Shift 松开时机错位导致卡键。
    if (!text.isEmpty() && key != Qt::Key_Space
        && !(modifiers & (int(Qt::ControlModifier) | int(Qt::AltModifier) | int(Qt::MetaModifier)))) {
        QList<quint32> typed;
        for (QChar ch : text) {
            if (ch.unicode() >= 0x20) typed.append(0x10000u | ch.unicode());
        }
        if (!typed.isEmpty()) {
            for (auto code : typed) {
                sendKey(code, true);
                sendKey(code, false);
            }
            return;
        }
    }
#endif
    QList<quint32> codes;
#ifdef Q_OS_WIN
    quint32 code = virtualKey(key);
    if (!code && nativeVirtual > 0 && nativeVirtual < 256) {
        code = nativeVirtual;
    }
    if (code) codes.append(code);
#else
    Q_UNUSED(nativeVirtual) Q_UNUSED(text) Q_UNUSED(modifiers)
    if (display()) {
        const auto sym = symbol(key);
        if (sym != NoSymbol) {
            const auto code = XKeysymToKeycode(display(), sym);
            if (code) codes.append(code);
        }
    }
#endif
    const auto prev = m_keys.take(trackKey);
    for (auto oldCode : prev) {
        if (!codes.contains(oldCode)) sendKey(oldCode, false);
    }
    for (auto code : codes) sendKey(code, true);
    m_keys[trackKey] = codes;
}

void InputInjector::move(QPoint point) {
#ifdef Q_OS_WIN
    INPUT input{}; input.type = INPUT_MOUSE;
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (qEnvironmentVariableIsSet("KOALA_INPUT_DIAGNOSTICS")) {
        DWORD foreground = 0; GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
        qInfo() << "SendInput move" << point << "virtual desktop" << x << y << width << height << "foreground pid" << foreground;
    }
    input.mi.dx = qBound(0, (point.x() - x) * 65535 / qMax(1, width - 1), 65535);
    input.mi.dy = qBound(0, (point.y() - y) * 65535 / qMax(1, height - 1), 65535);
    input.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_MOVE;
    if (SendInput(1, &input, sizeof(input)) != 1) qWarning() << "考拉熊教学系统: SendInput failed" << GetLastError();
#else
    if (display()) { XTestFakeMotionEvent(display(), -1, point.x(), point.y(), CurrentTime); XFlush(display()); }
#endif
}

void InputInjector::button(int value, bool down) {
#ifdef Q_OS_WIN
    INPUT input{}; input.type = INPUT_MOUSE;
    if (value == Qt::LeftButton) input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    else if (value == Qt::RightButton) input.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    else if (value == Qt::MiddleButton) input.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
    else return;
    if (SendInput(1, &input, sizeof(input)) != 1) qWarning() << "考拉熊教学系统: SendInput failed" << GetLastError();
#else
    const auto code = value == Qt::LeftButton ? 1 : value == Qt::MiddleButton ? 2 : value == Qt::RightButton ? 3 : 0;
    if (code && display()) { XTestFakeButtonEvent(display(), code, down, CurrentTime); XFlush(display()); }
#endif
    if (down) m_buttons[value] = true; else m_buttons.remove(value);
}

void InputInjector::releaseAll() {
    for (const auto& codes : m_keys) for (auto code : codes) sendKey(code, false);
    m_keys.clear();
    const auto buttons = m_buttons.keys();
    for (int value : buttons) button(value, false);
}

void InputInjector::apply(const RustClient::InputMessage& event, QRect desktop, QSize canvas) {
    if (event.kind == RustClient::InputReleaseAll) { releaseAll(); return; }
    if ((event.kind == RustClient::InputMove || event.kind == RustClient::InputButton) && canvas.isValid() && desktop.isValid()) {
        const int x = qBound(0, event.x, canvas.width() - 1);
        const int y = qBound(0, event.y, canvas.height() - 1);
        move(desktop.topLeft() + QPoint(x * desktop.width() / canvas.width(), y * desktop.height() / canvas.height()));
    }
    if (event.kind == RustClient::InputText) {
        const auto text = event.text.left(16384);
#ifdef Q_OS_WIN
        for (const auto ch : text) { const quint32 code = 0x10000u | ch.unicode(); sendKey(code, true); sendKey(code, false); }
#else
        for (const auto ch : text) { key(ch.toUpper().unicode(), 0, QString(ch), true, 0); key(ch.toUpper().unicode(), 0, {}, false, 0); }
#endif
        return;
    }
    if (event.kind == RustClient::InputButton) {
        button(event.button, event.pressed);
    } else if (event.kind == RustClient::InputKey) {
        key(event.key, event.nativeVirtual, event.text, event.pressed, event.modifiers);
    } else if (event.kind == RustClient::InputWheel) {
#ifdef Q_OS_WIN
        if (event.dx) {
            INPUT input{}; input.type = INPUT_MOUSE; input.mi.dwFlags = MOUSEEVENTF_HWHEEL; input.mi.mouseData = DWORD(event.dx);
            if (SendInput(1, &input, sizeof(input)) != 1) qWarning() << "考拉熊教学系统: SendInput failed" << GetLastError();
        }
        if (event.dy) {
            INPUT input{}; input.type = INPUT_MOUSE; input.mi.dwFlags = MOUSEEVENTF_WHEEL; input.mi.mouseData = DWORD(event.dy);
            if (SendInput(1, &input, sizeof(input)) != 1) qWarning() << "考拉熊教学系统: SendInput failed" << GetLastError();
        }
#else
        if (display()) {
            const int code = event.dy > 0 ? 4 : 5;
            for (int i = 0; i < qMin(20, qAbs(event.dy) / 120); ++i) {
                XTestFakeButtonEvent(display(), code, true, CurrentTime);
                XTestFakeButtonEvent(display(), code, false, CurrentTime);
            }
            XFlush(display());
        }
#endif
    }
}
