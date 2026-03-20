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

// Структура заголовка пакета
#pragma pack(push, 1)

struct DataPacketHeader {
    uint32_t magic;
    uint32_t seq_num;
    uint64_t file_offset;
    uint32_t chunk_size;
    uint32_t crc32;
    uint16_t name_len;
};

#pragma pack(pop)

// Структура сущности в манифесте
struct Entry {
    string relPath;     // относительный путь (в имени файла) для манифеста
    string absPath;     // абсолютный путь на диске (для чтения)
    bool isDir;         // true = директория, false = файл
    uint64_t size;        // размер файла (0 для директорий)
    uint32_t crc32;       // CRC32 для файлов
};

// Константы передачи
static const int CHUNK_SIZE = 1300;
static const int MAX_RETRIES = 3;
static const int DELAY_MS = 200;


static void closeSocketAuto(int sock) {
#if defined(_WIN32) || defined(_WIN64)
    closesocket((SOCKET)sock);
#else
    close(sock);
#endif
}

// RAII-обёртка для сокета
class SocketWrapper {
    int sock_;
public:
    explicit SocketWrapper(int sock) : sock_(sock) {}
    ~SocketWrapper() { closeSocketAuto(sock_); }
    operator int() const { return sock_; }
    SocketWrapper(const SocketWrapper&) = delete;
    SocketWrapper& operator=(const SocketWrapper&) = delete;
};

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
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1) crc = (crc >> 1) ^ 0xEDB88320;
            else crc >>= 1;
        }
    }
    return ~crc;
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
    const char* suffixes[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

static string formatSpeed(double bytesPerSec) {
    const char* suffixes[] = { "B/s", "KB/s", "MB/s", "GB/s" };
    double v = bytesPerSec;
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

// Функция отправки пакета с единым интерфейсом
bool sendPacket(int sock, const void* data, size_t size, const sockaddr_in& destAddr) {
#if defined(_WIN32) || defined(_WIN64)
    int sent = sendto((SOCKET)sock, static_cast<const char*>(data),
        static_cast<int>(size), 0,
        (struct sockaddr*)&destAddr, sizeof(destAddr));
    return sent != SOCKET_ERROR;
#else
    ssize_t sent = sendto(sock, data, size, 0,
        (struct sockaddr*)&destAddr, sizeof(destAddr));
    return sent >= 0;
#endif
}

// Расчёт оптимального размера чанка под MTU
size_t calculateOptimalChunkSize() {
    const size_t MTU = 1500;
    const size_t HEADER_OVERHEAD = sizeof(DataPacketHeader) + 255;
    size_t available = MTU - HEADER_OVERHEAD;
    return (CHUNK_SIZE < available) ? static_cast<size_t>(CHUNK_SIZE) : available;
}

// Отправка чанка файла с заголовком и CRC
bool sendFileChunk(int sock, const Entry& e, uint64_t offset,
    const char* buffer, size_t n,
    uint32_t& seq_num, const sockaddr_in& destAddr) {
    DataPacketHeader header{};
    header.magic = htonl(0x44415441);
    header.seq_num = htonl(seq_num++);
    header.file_offset = htonll(offset); // если доступно, иначе htonl для младших 32 бит
    header.chunk_size = htonl(static_cast<uint32_t>(n));
    header.name_len = htons(static_cast<uint16_t>(e.relPath.size()));

    // Формируем полный пакет для расчёта CRC
    std::vector<uint8_t> packet;
    packet.reserve(sizeof(header) + header.name_len + n);

    // Копируем заголовок
    packet.insert(packet.end(),
        reinterpret_cast<const uint8_t*>(&header),
        reinterpret_cast<const uint8_t*>(&header) + sizeof(header));
    // Имя файла
    packet.insert(packet.end(), e.relPath.begin(), e.relPath.end());
    // Данные
    packet.insert(packet.end(), buffer, buffer + n);

    // Считаем CRC для всего пакета
    header.crc32 = htonl(crc32_update(0xFFFFFFFF, packet.data(), packet.size()) ^ 0xFFFFFFFF);

    cout << "DEBUG: Sending packet " << ntohl(header.seq_num)
        << ", size: " << n << " bytes, CRC: " << ntohl(header.crc32) << endl;

    return sendPacket(sock, packet.data(), packet.size(), destAddr);
}

// Улучшенный прогресс-бар с номером последовательности
void updateProgress(const Entry& e, uint64_t bytesSent, uint64_t totalSize,
    const chrono::steady_clock::time_point& startTime,
    uint32_t seqNum) {
    auto now = chrono::steady_clock::now();
    auto elapsed = now - startTime;
    double elapsedSeconds = chrono::duration_cast<chrono::duration<double>>(elapsed).count();
    double speed = elapsedSeconds > 0.0 ? (double)bytesSent / elapsedSeconds : 0.0;
    int percent = totalSize > 0 ? static_cast<int>((bytesSent * 100) / totalSize) : 0;

    cout << "\rSending: " << e.relPath << " " << percent << "% "
        << formatBytes(bytesSent) << "/" << formatBytes(totalSize)
        << " at " << formatSpeed(speed)
        << " Seq: " << seqNum << "   " << flush;
}


// Логирование информации о передаче
void logTransferInfo(const vector<Entry>& entries, const string& manifestJson) {
    ofstream log("transfer_log.json");
    log << "{\"timestamp\":\""
        << chrono::system_clock::to_time_t(chrono::system_clock::now()) << "\",\n"
        << "\"total_files\":" << entries.size() << ",\n"
        << "\"manifest_size\":" << manifestJson.size() << ",\n"
        << "\"entries\":" << manifestJson << "}\n";
}

// Создание JSON-манифеста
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

// Сбор записей по директории (рекурсивно)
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

// Сбор для единичного файла/папки через --files
static bool gatherFromFilesList(vector<Entry>& out, const string& list) {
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
                    // relPath здесь — имя файла без пути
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

int main(int argc, char** argv) {
    static_assert(sizeof(DataPacketHeader) == 26, "DataPacketHeader size mismatch");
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

    SocketWrapper sock(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (sock < 0) {
        perror("socket");
        closeSockets();
        return 1;
    }

    struct sockaddr_in destAddr;
    if (!prepareDestAddr(destIp, port, destAddr)) {
        fprintf(stderr, "Invalid destination address: %s\n", destIp.c_str());
        closeSockets();
        return 1;
    }

    // Формирование манифеста
    string manifestJson = makeManifestJson(entries);
    logTransferInfo(entries, manifestJson);

    // Передача манифеста (несколько попыток)
    uint32_t global_seq_num = 0;
    for (int pass = 0; pass < MAX_RETRIES; ++pass) {
        if (!sendPacket(sock, manifestJson.data(), manifestJson.size(), destAddr)) {
            cerr << "Failed to send manifest (pass " << pass + 1 << ")" << endl;
            sleepMs(DELAY_MS);
        }
        else {
            cout << "Manifest sent successfully (pass " << pass + 1 << ")" << endl;
            break;
        }
    }

    sleepMs(DELAY_MS); // Небольшая пауза перед передачей файлов

    // Передача файлов
    for (const auto& e : entries) {
        if (e.isDir) continue; // Пропускаем директории

        cout << "Sending file: " << e.relPath << " (" << formatBytes(e.size) << ")" << endl;
        auto fileStart = chrono::steady_clock::now();  // теперь time_point, а не double
        uint64_t offset = 0;
        ifstream in(e.absPath, ios::binary);
        char buffer[CHUNK_SIZE];
        size_t optimal_chunk_size = calculateOptimalChunkSize();

        while (in) {
            in.read(buffer, optimal_chunk_size);
            streamsize n = in.gcount();
            if (n <= 0) break;

            if (!sendFileChunk(sock, e, offset, buffer, n, global_seq_num, destAddr)) {
                cerr << "Failed to send chunk at offset " << offset << endl;
            }
            offset += n;
            updateProgress(e, offset, e.size, fileStart, global_seq_num - 1);  // передаём time_point
        }
        cout << endl; // Новая строка после завершения файла
    }

    // Отправка сигнала завершения
    string doneMsg = "DONE";
    for (int i = 0; i < 3; ++i) { // Отправляем 3 раза для надёжности
        sendPacket(sock, doneMsg.data(), doneMsg.size(), destAddr);
        sleepMs(100);
    }

    cout << "Transfer completed successfully!" << endl;
    closeSockets();
    return 0;
}