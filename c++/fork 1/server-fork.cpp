#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <chrono>
#include <cstdio>

#if defined(_WIN32) || defined(_WIN64)
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef int socklen_t;
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

// ---------- filesystem compatibility wrapper ----------
#ifndef FS_COMPATIBILITY
#define FS_COMPATIBILITY

#if defined(__has_include)
#if __has_include(<filesystem>)
#include <filesystem>
namespace fs = std::filesystem;
#elif __has_include(<experimental/filesystem>)
#include <experimental/filesystem>
namespace fs = std::experimental::filesystem;
#else
#error "Filesystem library is not available. Please enable C++17 or install Boost."
#endif
#else
  // По умолчанию попробуем подключить обычный <filesystem> (если компилятор поддерживает)
#include <filesystem>
namespace fs = std::filesystem;
#endif

#endif // FS_COMPATIBILITY
// ---------------------------------------------------------

using namespace std;

// Константы передачи
static const int CHUNK_SIZE = 4096;
static const int MAX_RETRIES = 3;
static const int DELAY_MS = 200;

// Экранирование строк для JSON
static string jsonEscape(const string& s) {
    string out;
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out += c;
        }
    }
    return out;
}

// CRC32 (табличного алгоритма без таблицы, поэтапная сборка)
static uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1) crc = (crc >> 1) ^ 0xEDB88320;
            else crc >>= 1;
        }
    }
    return crc;
}

static uint32_t computeFileCRC32(const string& path) {
    ifstream in(path, ios::binary);
    if (!in) return 0;
    uint32_t crc = 0xFFFFFFFF;
    char buf[4096];
    while (in) {
        in.read(buf, sizeof(buf));
        streamsize n = in.gcount();
        if (n > 0) crc = crc32_update(crc, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n));
    }
    return crc ^ 0xFFFFFFFF;
}

// Заголовок данных: DATA|<name_len>|<name>|<offset>|<chunk_size>\n
static string makeDataHeader(const string& name, uint64_t offset, uint32_t chunkSize) {
    ostringstream oss;
    oss << "DATA|" << name.size() << "|" << name << "|" << offset << "|" << chunkSize << "\n";
    return oss.str();
}

// Sleep-политика (кросс-платформенная)
static void sleepMs(int ms) {
#if defined(_WIN32) || defined(_WIN64)
    Sleep(ms);
#else
    usleep(ms * 1000);
#endif
}

// Открытие и закрытие сокетов
static bool initSockets() {
#if defined(_WIN32) || defined(_WIN64)
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

static void closeSockets() {
#if defined(_WIN32) || defined(_WIN64)
    WSACleanup();
#else
    // ничего
#endif
}

static void closeSocketAuto(int sock) {
#if defined(_WIN32) || defined(_WIN64)
    closesocket((SOCKET)sock);
#else
    close(sock);
#endif
}

static bool parseUint16(const string& s, uint16_t& out) {
    try {
        long v = stol(s);
        if (v < 0 || v > 65535) return false;
        out = static_cast<uint16_t>(v);
        return true;
    }
    catch (...) {
        return false;
    }
}

static bool prepareDestAddr(const string& ip, uint16_t port, struct sockaddr_in& destAddr) {
    memset(&destAddr, 0, sizeof(destAddr));
    destAddr.sin_family = AF_INET;
    destAddr.sin_port = htons(port);
#if defined(_WIN32) || defined(_WIN64)
    int ret = InetPtonA(AF_INET, ip.c_str(), &destAddr.sin_addr);
    return ret == 1;
#else
    return inet_pton(AF_INET, ip.c_str(), &destAddr.sin_addr) == 1;
#endif
}

// Прогресс-бар (форматируемый)
static string formatBytes(uint64_t bytes) {
    const char* suffixes[] = { "B","KB","MB","GB","TB" };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

static string formatSpeed(double bytesPerSec) {
    const char* suffixes[] = { "B/s","KB/s","MB/s","GB/s" };
    double v = bytesPerSec;
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

// Структура сущности в манифесте
struct Entry {
    string relPath;     // относительный путь (в имени файла) для манифеста
    string absPath;     // абсолютный путь на диске (для чтения)
    bool isDir;         // true = директория, false = файл
    uint64_t size;        // размер файла (0 для директорий)
    uint32_t crc32;       // CRC32 для файлов
};

// Манифест: массив каталогов и файлов
static string makeManifestJson(const vector<Entry>& entries) {
    stringstream ss;
    ss << "{\"type\":\"manifest\",\"entries\":[";
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (e.isDir) {
            ss << "{\"type\":\"dir\",\"name\":\"" << jsonEscape(e.relPath) << "\"}";
        }
        else {
            ss << "{\"type\":\"file\",\"name\":\"" << jsonEscape(e.relPath)
                << "\",\"size\":" << e.size
                << ",\"crc32\":" << e.crc32 << "}";
        }
        if (i + 1 < entries.size()) ss << ",";
    }
    ss << "]}";
    return ss.str();
}

// Функция сборки записей по директории (рекурсивно)
static bool gatherFromDir(vector<Entry>& out, const string& dirPath) {
    fs::path root(dirPath);
    if (!fs::exists(root) || !fs::is_directory(root)) return false;
    try {
        for (auto& entry : fs::recursive_directory_iterator(root)) {
            fs::path rel = fs::relative(entry.path(), root);
            string relStr = rel.generic_string(); // используется /
            if (entry.is_directory()) {
                if (relStr != ".") {
                    Entry e{ relStr, entry.path().string(), true, 0, 0 };
                    out.push_back(move(e));
                }
            }
            else if (entry.is_regular_file()) {
                Entry e{ relStr, entry.path().string(), false,
                        (uint64_t)fs::file_size(entry.path()), 0 };
                out.push_back(move(e));
            }
        }
        return true;
    }
    catch (...) {
        return false;
    }
}

// Гадание для единичного файла/папки через --files
static bool gatherFromFilesList(vector<Entry>& out, const string& list) {
    // В простом варианте: список файлов/папок через точку с запятой
    size_t pos = 0;
    auto trim = [](string s) {
        const char* ws = " \t\r\n";
        size_t l = s.find_first_not_of(ws);
        if (l == string::npos) return string{};
        size_t r = s.find_last_not_of(ws);
        return s.substr(l, r - l + 1);
        };
    while (pos < list.size()) {
        size_t next = list.find(';', pos);
        string token = list.substr(pos, next == string::npos ? string::npos : next - pos);
        token = trim(token);
        if (!token.empty()) {
            fs::path p(token);
            if (fs::exists(p)) {
                if (fs::is_directory(p)) {
                    // Рекурсивно добавляем структуру директории
                    gatherFromDir(out, p.string());
                }
                else if (fs::is_regular_file(p)) {
                    Entry e{ p.filename().string(), p.string(), false,
                            (uint64_t)fs::file_size(p), 0 };
                    // relPath здесь - имя файла без пути
                    e.relPath = p.filename().string();
                    out.push_back(move(e));
                }
            }
        }
        if (next == string::npos) break;
        pos = next + 1;
    }
    return true;
}

// Кросс-платформенная инициализация
static bool initWinSock() {
#if defined(_WIN32) || defined(_WIN64)
    return WSAStartup(MAKEWORD(2, 2), new WSADATA) == 0;
#else
    return true;
#endif
}

int main(int argc, char** argv) {
    // Параметры
    string portStr, destIp, srcDir, filesList;
    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if (a == "--port" && i + 1 < argc) portStr = argv[++i];
        else if (a == "--dest-ip" && i + 1 < argc) destIp = argv[++i];
        else if (a == "--src-dir" && i + 1 < argc) srcDir = argv[++i];
        else if (a == "--files" && i + 1 < argc) filesList = argv[++i];
    }

    if (portStr.empty() || destIp.empty() || (srcDir.empty() && filesList.empty())) {
        fprintf(stderr, "Usage: server --port <port> --dest-ip <ip> [--src-dir <dir> | --files \"p1;p2\"]\n");
        return 1;
    }

    uint16_t port;
    if (!parseUint16(portStr, port)) {
        fprintf(stderr, "Invalid port: %s\n", portStr.c_str());
        return 1;
    }

    // Сбор файлов/директорий
    vector<Entry> entries;
    if (!srcDir.empty()) {
        if (!gatherFromDir(entries, srcDir)) {
            fprintf(stderr, "Failed to read directory: %s\n", srcDir.c_str());
            return 1;
        }
    }
    else {
        if (!gatherFromFilesList(entries, filesList)) {
            fprintf(stderr, "Failed to parse files list: %s\n", filesList.c_str());
            return 1;
        }
    }

    // Сортировка по относительному пути для детерминированности
    sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return a.relPath < b.relPath;
        });

    // Вычисляем CRC32 для файлов
    for (auto& e : entries) {
        if (!e.isDir) {
            e.crc32 = computeFileCRC32(e.absPath);
        }
    }

    // Инициализация сокетов
    if (!initSockets()) {
        fprintf(stderr, "Failed to initialize sockets.\n");
        return 1;
    }

#if defined(_WIN32) || defined(_WIN64)
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#else
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#endif
    if (sock < 0) {
        perror("socket");
        closeSockets();
        return 1;
    }

    struct sockaddr_in destAddr;
    if (!prepareDestAddr(destIp, port, destAddr)) {
        fprintf(stderr, "Invalid destination address: %s\n", destIp.c_str());
        closeSocketAuto(sock);
        closeSockets();
        return 1;
    }

    // Рекомендовано: идемпотентная отправка — повторные проходы
    string manifestJson;
    string manifest;
    const size_t numEntries = entries.size();

    // Передача в несколько проходов
    for (int pass = 0; pass < MAX_RETRIES; ++pass) {
        if (pass == 0) {
            // формируем манифест
            manifestJson = makeManifestJson(entries);
            manifest = manifestJson;

            // Прогресс-бар для манифеста
            auto manifestStart = chrono::steady_clock::now();
#if defined(_WIN32) || defined(_WIN64)
            int res = sendto((SOCKET)sock, manifest.data(), (int)manifest.size(), 0,
                (struct sockaddr*)&destAddr, sizeof(destAddr));
            if (res == SOCKET_ERROR) {
                fprintf(stderr, "sendto manifest failed, error: %d\n", WSAGetLastError());
                closeSocketAuto(sock);
                closeSockets();
                return 1;
            }
#else
            ssize_t res = sendto(sock, manifest.data(), manifest.size(), 0,
                (struct sockaddr*)&destAddr, sizeof(destAddr));
            if (res < 0) {
                perror("sendto manifest");
                closeSocketAuto(sock);
                closeSockets();
                return 1;
            }
#endif
            auto manifestEnd = chrono::steady_clock::now();
            double elapsed = chrono::duration_cast<chrono::duration<double>>(manifestEnd - manifestStart).count();
            uint64_t sentBytes = manifest.size();
            double speed = elapsed > 0.0 ? (double)sentBytes / elapsed : 0.0;
            cout << "\nManifest sent: " << sentBytes << " B in " << elapsed << " s ("
                << formatSpeed(speed) << ")." << endl;
        }

        // Передача файлов (только файлы, директории без данных)
        for (const auto& e : entries) {
            if (e.isDir) continue; // для директорий данных нет
            ifstream in(e.absPath, ios::binary);
            if (!in) {
                cerr << "Cannot open " << e.absPath << endl;
                continue;
            }

            uint64_t offset = 0;
            char buffer[CHUNK_SIZE];

            // Прогресс по текущему файлу
            auto fileStart = chrono::steady_clock::now();
            uint64_t fileBytesSent = 0;
            uint64_t totalFileSize = e.size;

            // Передача файла чанками
            while (in) {
                in.read(buffer, CHUNK_SIZE);
                streamsize n = in.gcount();
                if (n <= 0) break;

                string header = makeDataHeader(e.relPath, offset, static_cast<uint32_t>(n));
                string payload = header;
                payload.append(buffer, static_cast<size_t>(n));

#if defined(_WIN32) || defined(_WIN64)
                int sent = sendto((SOCKET)sock, payload.data(), (int)payload.size(), 0,
                    (struct sockaddr*)&destAddr, sizeof(destAddr));
                if (sent == SOCKET_ERROR) {
                    fprintf(stderr, "sendto data failed, error: %d\n", WSAGetLastError());
                    in.close();
                    closeSocketAuto(sock);
                    closeSockets();
                    return 1;
                }
#else
                ssize_t sent = sendto(sock, payload.data(), payload.size(), 0,
                    (struct sockaddr*)&destAddr, sizeof(destAddr));
                if (sent < 0) {
                    perror("sendto data");
                    in.close();
                    closeSocketAuto(sock);
                    closeSockets();
                    return 1;
                }
#endif

                offset += static_cast<uint64_t>(n);
                fileBytesSent += static_cast<uint64_t>(n);

                // Обновление прогресса
                auto now = chrono::steady_clock::now();
                double elapsed = chrono::duration_cast<chrono::duration<double>>(now - fileStart).count();
                double speed = elapsed > 0.0 ? (double)fileBytesSent / elapsed : 0.0;
                int percent = (int)((fileBytesSent * 100) / totalFileSize);
                cout << "\rSending: " << e.relPath << " " << percent << "% "
                    << formatBytes(fileBytesSent) << "/" << formatBytes(totalFileSize)
                    << " at " << formatSpeed(speed) << "   " << flush;
            }
            in.close();
            cout << endl; // завершаем вывод прогресса по файлу
        }

        if (pass < MAX_RETRIES - 1) {
            sleepMs(DELAY_MS);
        }
    }

    // DONE после последнего прохода
#if defined(_WIN32) || defined(_WIN64)
    const char* doneStr = "DONE\n";
    int doneRes = sendto((SOCKET)sock, doneStr, (int)strlen(doneStr), 0,
        (struct sockaddr*)&destAddr, sizeof(destAddr));
    if (doneRes == SOCKET_ERROR) {
        fprintf(stderr, "sendto DONE failed, error: %d\n", WSAGetLastError());
        closeSocketAuto(sock);
        closeSockets();
        return 1;
    }
#else
    const char* doneStr = "DONE\n";
    ssize_t doneRes = sendto(sock, doneStr, strlen(doneStr), 0,
        (struct sockaddr*)&destAddr, sizeof(destAddr));
    if (doneRes < 0) {
        perror("sendto DONE");
        closeSocketAuto(sock);
        closeSockets();
        return 1;
    }
#endif

    closeSocketAuto(sock);
    closeSockets();
    return 0;
}