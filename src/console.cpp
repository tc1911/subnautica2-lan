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

void writeLocked(const char* text, WORD color) {
    std::lock_guard<std::mutex> lock(g_out);
    if (g_console != nullptr) {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        const WORD previous = GetConsoleScreenBufferInfo(g_console, &info) ? info.wAttributes : color;
        SetConsoleTextAttribute(g_console, color);
        DWORD written = 0;
        WriteFile(g_console, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
        SetConsoleTextAttribute(g_console, previous);
    }
    std::fputs(text, stdout);
    std::fflush(stdout);
}

void dispatch(const std::string& line) {
    void (*handler)(const std::string&) = g_handler;
    if (handler != nullptr) {
        handler(line);
    } else {
        consolePrintf("no command handler yet\n");
    }
}

void readerLoop() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    std::string pending;
    char buffer[512];
    while (g_active.load(std::memory_order_relaxed)) {
        DWORD read = 0;
        if (input == nullptr || !ReadFile(input, buffer, sizeof(buffer), &read, nullptr) || read == 0) {
            Sleep(200);
            continue;
        }
        for (DWORD i = 0; i < read; ++i) {
            const char c = buffer[i];
            if (c == '\r' || c == '\n') {
                if (!pending.empty()) {
                    const std::string line = pending;
                    pending.clear();
                    dispatch(line);
                }
            } else if (c == '\b') {
                if (!pending.empty()) {
                    pending.pop_back();
                }
            } else if (static_cast<unsigned char>(c) >= 32) {
                pending.push_back(c);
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
    g_console = GetStdHandle(STD_OUTPUT_HANDLE);

    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    freopen_s(&stream, "CONIN$", "r", stdin);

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
}

}  // namespace sn2lan
