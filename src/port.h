// What differs between Linux, macOS and Windows.
#pragma once
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
#else
#include <poll.h>
#include <unistd.h>
#endif
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

std::filesystem::path exePath();
void* openLib(const std::string& path);     // nullptr on failure, see libError()
void* libSymbol(void* lib, const char* name);
std::string libError();
int runCommand(const std::vector<std::string>& argv);  // waits; the exit code, or 127
std::filesystem::path makeTempDir();        // empty on failure
void setEnv(const std::string& name, const std::string& value);
struct tm localTime(time_t t);
void initConsole();                         // UTF-8, no newline translation
extern const char* const platformName;

// Sockets never block. The error of the last call: 0 for "try again later", -1 for a real one.
int netOpenServer(int port);                // -1 on failure
int netAccept(int server);
int netSend(int fd, const char* p, size_t n);
int netRecv(int fd, char* p, size_t n);
bool netAgain();                            // the last call failed only because it would block
bool netFull();                             // ... or because too many files are open
std::string netError();
void netClose(int fd);
int pollFds(struct pollfd* p, size_t n, int timeout);

// Stacks for goroutines.
struct Stack {
    char* low = nullptr;                    // lowest usable address; on Windows known only once it runs
    size_t size = 0;
    char* sp = nullptr;                     // valid while suspended
    void* fiber = nullptr;                  // Windows
};
bool stackNew(Stack& s, size_t size, void (*entry)());
void stackFree(Stack& s);
void stackIdle(Stack& s);                   // give the memory back but keep the stack usable for stackNew
void stackEnter(Stack& s);                  // first thing on a new stack
void stackSwitch(Stack& from, Stack& to);
