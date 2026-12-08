#include "console.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace sn2lan {

namespace {

std::mutex g_out;
std::atomic<bool> g_active{false};
void (*g_handler)(const std::string&) = nullptr;
HANDLE g_console = nullptr;
std::string g_line;  // what the user has typed so far

constexpr const char* kPrompt = "> ";

WORD colorFor(LogLevel level) {
    switch (level) {
        case LogLevel::Error:
            return FOREGROUND_RED | FOREGROUND_INTENSITY;
        case LogLevel::Warn:
            return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
        case LogLevel::Debug:
            return FOREGROUND_INTENSITY;
        case LogLevel::Info:
        default:
            return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    }
}

void clearRowLocked() {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(g_console, &info)) {
        return;
    }
    const COORD start{0, info.dwCursorPosition.Y};
    DWORD written = 0;
    FillConsoleOutputCharacterA(g_console, ' ', static_cast<DWORD>(info.dwSize.X), start, &written);
    SetConsoleCursorPosition(g_console, start);
}

void drawInputLocked() {
    const std::string text = std::string(kPrompt) + g_line;
    DWORD written = 0;
    WriteConsoleA(g_console, text.c_str(), static_cast<DWORD>(text.size()), &written, nullptr);
}

// The input line always owns the cursor row: wipe it, print the log line (which
// ends with '\n'), then put the prompt and whatever the user typed back.
void writeLocked(const char* text, WORD color) {
    std::lock_guard<std::mutex> lock(g_out);
    if (g_console == nullptr) {
        return;
    }
    clearRowLocked();
    CONSOLE_SCREEN_BUFFER_INFO info{};
    const WORD previous = GetConsoleScreenBufferInfo(g_console, &info) ? info.wAttributes : color;
    SetConsoleTextAttribute(g_console, color);
    DWORD written = 0;
    WriteConsoleA(g_console, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    SetConsoleTextAttribute(g_console, previous);
    drawInputLocked();
}

void dispatch(const std::string& line) {
    void (*handler)(const std::string&) = g_handler;
    if (handler != nullptr) {
        handler(line);
    } else {
        consolePrintf("no command handler yet");
    }
}

void readerLoop() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr) {
        return;
    }
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode)) {
        // We do our own echo so the prompt survives the log scrolling past.
        mode &= ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_INSERT_MODE);
        SetConsoleMode(input, mode);
    }
    {
        std::lock_guard<std::mutex> lock(g_out);
        if (g_console != nullptr) {
            drawInputLocked();
        }
    }

    char buffer[256];
    bool lastWasCarriageReturn = false;
    while (g_active.load(std::memory_order_relaxed)) {
        DWORD read = 0;
        if (!ReadFile(input, buffer, sizeof(buffer), &read, nullptr) || read == 0) {
            Sleep(50);
            continue;
        }
        for (DWORD i = 0; i < read; ++i) {
            const char c = buffer[i];
            if (c == '\r' || c == '\n') {
                if (c == '\n' && lastWasCarriageReturn) {
                    lastWasCarriageReturn = false;
                    continue;
                }
                lastWasCarriageReturn = (c == '\r');
                std::string line;
                {
                    std::lock_guard<std::mutex> lock(g_out);
                    line.swap(g_line);
                    clearRowLocked();
                    DWORD written = 0;
                    WriteConsoleA(g_console, "\n", 1, &written, nullptr);
                    drawInputLocked();
                }
                if (!line.empty()) {
                    dispatch(line);
                }
            } else if (c == '\b') {
                std::lock_guard<std::mutex> lock(g_out);
                if (!g_line.empty()) {
                    g_line.pop_back();
                }
                clearRowLocked();
                drawInputLocked();
            } else if (c == 0x15) {  // Ctrl+U
                std::lock_guard<std::mutex> lock(g_out);
                g_line.clear();
                clearRowLocked();
                drawInputLocked();
            } else if (static_cast<unsigned char>(c) >= 32 && static_cast<unsigned char>(c) < 127) {
                std::lock_guard<std::mutex> lock(g_out);
                if (g_line.size() < 512) {
                    g_line.push_back(c);
                    DWORD written = 0;
                    WriteConsoleA(g_console, &c, 1, &written, nullptr);
                }
            }
        }
    }
}

}  // namespace

void consoleStart() {
    if (g_active.exchange(true)) {
        return;
    }
    if (GetConsoleWindow() == nullptr && !AllocConsole()) {
        g_active.store(false);
        return;
    }
    SetConsoleTitleW(L"SN2LAN - log console (type help)");
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    // Nothing is reopened on CONOUT$: a second CRT-level writer on the same
    // screen buffer keeps its own file offset and ends up fighting with the
    // handle-level writes for the cursor.
    g_console = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_console == nullptr) {
        g_active.store(false);
        return;
    }

    // The engine writes its own log straight to the console as well, which
    // scribbles over the prompt line. Point the process std handles at a hidden
    // screen buffer so that noise goes nowhere while our own output keeps using
    // the visible one.
    CONSOLE_SCREEN_BUFFER_INFO screen{};
    if (GetConsoleScreenBufferInfo(g_console, &screen)) {
        HANDLE hidden = CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE,
                                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                                  CONSOLE_TEXTMODE_BUFFER, nullptr);
        if (hidden != INVALID_HANDLE_VALUE) {
            SetConsoleScreenBufferSize(hidden, screen.dwSize);
            SetStdHandle(STD_OUTPUT_HANDLE, hidden);
            SetStdHandle(STD_ERROR_HANDLE, hidden);
        }
    }

    // Windows keeps a scrollback buffer far taller than the window, so new text
    // lands below the visible area and the window looks stuck at the top row.
    // Shrinking the buffer to the window makes it scroll like a terminal.
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(g_console, &info)) {
        const SHORT width = info.dwSize.X;
        const SHORT height = static_cast<SHORT>(info.srWindow.Bottom - info.srWindow.Top + 1);
        const SMALL_RECT tiny{0, 0, 0, 0};
        SetConsoleWindowInfo(g_console, TRUE, &tiny);
        if (SetConsoleScreenBufferSize(g_console, COORD{width, height})) {
            const SMALL_RECT window{0, 0, static_cast<SHORT>(width - 1), static_cast<SHORT>(height - 1)};
            SetConsoleWindowInfo(g_console, TRUE, &window);
        }
    }

    std::thread(readerLoop).detach();
}

bool consoleActive() {
    return g_active.load(std::memory_order_relaxed);
}

void consoleSetCommandHandler(void (*handler)(const std::string&)) {
    g_handler = handler;
}

void consoleMirror(LogLevel level, const char* message) {
    if (!g_active.load(std::memory_order_relaxed) || message == nullptr) {
        return;
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[2200];
    std::snprintf(line, sizeof(line), "[%02u:%02u:%02u] %s\n", st.wHour, st.wMinute, st.wSecond, message);
    writeLocked(line, colorFor(level));
}

void consolePrintf(const char* format, ...) {
    if (!g_active.load(std::memory_order_relaxed)) {
        return;
    }
    char message[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    std::string line(message);
    if (line.empty() || line.back() != '\n') {
        line.push_back('\n');
    }
    writeLocked(line.c_str(), colorFor(LogLevel::Info));
}

void consoleClear() {
    if (!g_active.load(std::memory_order_relaxed)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_out);
    if (g_console == nullptr) {
        return;
    }
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(g_console, &info)) {
        return;
    }
    const DWORD cells = static_cast<DWORD>(info.dwSize.X) * static_cast<DWORD>(info.dwSize.Y);
    const COORD home{0, 0};
    DWORD written = 0;
    FillConsoleOutputCharacterA(g_console, ' ', cells, home, &written);
    FillConsoleOutputAttribute(g_console, info.wAttributes, cells, home, &written);
    SetConsoleCursorPosition(g_console, home);
    drawInputLocked();
}

}  // namespace sn2lan
