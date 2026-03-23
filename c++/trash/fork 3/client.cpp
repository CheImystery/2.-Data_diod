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

// Структура заголовка пакета (должна быть идентична передатчику)
#pragma pack(push, 1)
struct DataPacketHeader {
    uint32_t magic;
    uint32_t seq_num;
    uint64_t file_offset;
    uint32_t chunk_size;
    uint32_t crc32;
    uint16_t name_len;
    uint32_t total_chunks;  // общее число чанков в файле
    uint32_t chunk_index; // номер текущего чанка
    uint32_t file_id;     // идентификатор файла
};
#pragma pack(pop)

static_assert(sizeof(DataPacketHeader) == 38, "DataPacketHeader size mismatch");

// Структура для отслеживания файлов
struct ReceivedFile {
    string relPath;
    string absPath;
    bool isDir;
    uint64_t size;
    uint32_t crc32;
    uint32_t totalChunks;
    vector<bool> receivedChunks; // флаг получения каждого чанка

    ReceivedFile(string r, string a, bool d, uint64_t s, uint32_t c, uint32_t tc)
        : relPath(r), absPath(a), isDir(d), size(s), crc32(c), totalChunks(tc) {
        receivedChunks.resize(totalChunks, false);
    }
};

// Константы
static const int CHUNK_SIZE = 1024;
static const string OUTPUT_DIR = "Out";
static const uint32_t SESSION_ID = 0x12345678;

// RAII-обёртка для сокета
class SocketWrapper {
    int sock_;
public:
    explicit SocketWrapper(int sock) : sock_(sock) {}
    ~SocketWrapper() {
#if defined(_WIN32) || defined(_WIN64)
        closesocket((SOCKET)sock_);
#else
        close(sock_);
#endif
    }
    operator int() const { return sock_; }
    SocketWrapper(const SocketWrapper&) = delete;
    SocketWrapper& operator=(const SocketWrapper&) = delete;
};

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
#endif
}

static bool parseUint16(const string& s, uint16_t& out) {
    try {
        long v = stol(s);
        if (v < 0 || v > 65535) return false;
        out = static_cast<uint16_t>(v);
        return true;
    } catch (...) {
        return false;
    }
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

// Форматирование размера
static string formatBytes(uint64_t bytes) {
    const char* suffixes[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

// Приём пакета
bool receivePacket(int sock, vector<uint8_t>& buffer, sockaddr_in& srcAddr) {
    socklen_t addrLen = sizeof(srcAddr);
    buffer.resize(CHUNK_SIZE + sizeof(DataPacketHeader) + 256); // буфер с запасом

#ifdef _WIN32
    int received = recvfrom((SOCKET)sock, reinterpret_cast<char*>(buffer.data()),
        static_cast<int>(buffer.size()), 0,
        (sockaddr*)&srcAddr, &addrLen);
    if (received == SOCKET_ERROR) return false;
    buffer.resize(received);
#else
    ssize_t received = recvfrom(sock, buffer.data(), buffer.size(), 0,
        (sockaddr*)&srcAddr, &addrLen);
    if (received < 0) return false;
    buffer.resize(received);
#endif
    return !buffer.empty();
}

// Проверка CRC пакета
bool verifyPacketCRC(const vector<uint8_t>& packet) {
    if (packet.size() < sizeof(DataPacketHeader)) return false;

    DataPacketHeader header;
    memcpy(&header, packet.data(), sizeof(header));

    uint32_t expectedCRC = ntohl(header.crc32);
    uint32_t calculatedCRC = crc32_update(0xFFFFFFFF, packet.data(), packet.size()) ^ 0xFFFFFFFF;

    return expectedCRC == calculatedCRC;
}

// Обработка манифеста

bool processManifest(const string& manifestJson, vector<ReceivedFile>& receivedFiles) {
    // Простой парсинг JSON для извлечения информации о файлах
    size_t entriesPos = manifestJson.find("\"entries\":[");
    if (entriesPos == string::npos) return false;

    entriesPos += 10; // длина "\"entries\":["

    cout << "Processing manifest with " << count(manifestJson.begin(), manifestJson.end(), '{') - 2
        << " entries..." << endl;

    size_t pos = entriesPos;
    uint32_t fileId = 1;

    while (pos < manifestJson.size()) {
        size_t start = manifestJson.find('{', pos);
        if (start == string::npos) break;
        size_t end = manifestJson.find('}', start);
        if (end == string::npos) break;

        string entryStr = manifestJson.substr(start, end - start + 1);

        // Извлекаем тип записи
        bool isDir = entryStr.find("\"type\":\"dir\"") != string::npos;

        // Извлекаем имя файла/директории
        size_t nameStart = entryStr.find("\"name\":\"");
        if (nameStart != string::npos) {
            nameStart += 8; // длина "\"name\":"
            size_t nameEnd = entryStr.find('"', nameStart);
            if (nameEnd != string::npos) {
                string relPath = entryStr.substr(nameStart, nameEnd - nameStart);

                // Создаём абсолютный путь в директории Out
                string absPath = OUTPUT_DIR + "/" + relPath;

                if (isDir) {
                    // Создаём директорию
                    fs::create_directories(absPath);
                    cout << "Created directory: " << absPath << endl;
                } else {
                    // Для файлов извлекаем размер и CRC
                    uint64_t size = 0;
                    size_t sizePos = entryStr.find("\"size\":");
                    if (sizePos != string::npos) {
                sizePos += 7; // длина "\"size\":"
                size_t commaPos = entryStr.find(',', sizePos);
                if (commaPos != string::npos) {
                    try {
                        size = stoull(entryStr.substr(sizePos, commaPos - sizePos));
            } catch (...) {
                size = 0;
            }
                }
            }

            uint32_t crc32 = 0;
            size_t crcPos = entryStr.find("\"crc32\":");
            if (crcPos != string::npos) {
                crcPos += 8; // длина "\"crc32\":"
                size_t commaPos = entryStr.find(',', crcPos);
                if (commaPos != string::npos) {
            try {
                crc32 = stoul(entryStr.substr(crcPos, commaPos - crcPos));
            } catch (...) {
                crc32 = 0;
            }
                }
            }

            uint32_t totalChunks = 0;
            size_t chunksPos = entryStr.find("\"total_chunks\":");
            if (chunksPos != string::npos) {
                chunksPos += 14; // длина "\"total_chunks\":"
                size_t commaPos = entryStr.find(',', chunksPos);
                if (commaPos != string::npos) {
            try {
                totalChunks = stoul(entryStr.substr(chunksPos, commaPos - chunksPos));
            } catch (...) {
                totalChunks = 0;
            }
                }
            }

            // Создаём запись для файла
            receivedFiles.emplace_back(relPath, absPath, false, size, crc32, totalChunks);
            cout << "Registered file: " << relPath
                << " (" << formatBytes(size) << ", CRC: " << crc32 << ")" << endl;
        }
    }

    pos = end + 1;
    fileId++;
}

return true;
}

// Вычисление CRC32 для файла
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

// Форматирование скорости
static string formatSpeed(double bytesPerSec) {
    const char* suffixes[] = { "B/s", "KB/s", "MB/s", "GB/s" };
    double v = bytesPerSec;
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

// Обработка принятого пакета данных
bool processDataPacket(const vector<uint8_t>& packet, vector<ReceivedFile>& receivedFiles) {
    if (!verifyPacketCRC(packet)) {
        cerr << "CRC mismatch, packet discarded" << endl;
        return false;
    }

    DataPacketHeader header;
    memcpy(&header, packet.data(), sizeof(header));

    if (ntohl(header.magic) != 0x44415441) {
        cerr << "Invalid magic number" << endl;
        return false;
    }

    // Извлекаем имя файла
    uint16_t nameLen = ntohs(header.name_len);
    string fileName(reinterpret_cast<const char*>(packet.data() + sizeof(header)), nameLen);

    const uint8_t* chunkData = packet.data() + sizeof(header) + nameLen;
    size_t chunkSize = ntohl(header.chunk_size);
    uint32_t chunkIndex = ntohl(header.chunk_index);
    uint32_t fileId = ntohl(header.file_id);
    uint64_t fileOffset = ntohll(header.file_offset);

    // Находим соответствующий файл
    ReceivedFile* fileEntry = nullptr;
    for (auto& file : receivedFiles) {
        if (file.file_id == fileId) {
            fileEntry = &file;
            break;
        }
    }

    if (!fileEntry) {
        cerr << "Unknown file ID: " << fileId << endl;
        return false;
    }

    // Создаём директорию, если нужно
    fs::create_directories(fs::path(fileEntry->absPath).parent_path());

    // Записываем чанк
    ofstream out(fileEntry->absPath, ios::binary | ios::in | ios::out);
    if (!out) {
        out.open(fileEntry->absPath, ios::binary);
    }
    out.seekp(fileOffset);
    out.write(reinterpret_cast<const char*>(chunkData), chunkSize);
    out.close();

    // Отмечаем чанк как полученный
    if (chunkIndex < fileEntry->receivedChunks.size()) {
        fileEntry->receivedChunks[chunkIndex] = true;
    }

    cout << "Received chunk " << chunkIndex << "/" << fileEntry->totalChunks
        << " for file " << fileName << " at offset " << fileOffset
        << " (" << chunkSize << " bytes)" << endl;

    return true;
}

int main(int argc, char** argv) {
    string portStr;

    // Парсинг аргументов командной строки
    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if (a == "--port" && i + 1 < argc) {
            portStr = argv[++i];
        }
    }

    // Проверка обязательных параметров
    if (portStr.empty()) {
        fprintf(stderr, "Usage: receiver --port <port>\n");
        return 1;
    }

    uint16_t port;
    if (!parseUint16(portStr, port)) {
        fprintf(stderr, "Invalid port: %s\n", portStr.c_str());
        return 1;
    }

    // Инициализация сокетов
    if (!initSockets()) {
        cerr << "Failed to initialize sockets" << endl;
        return 1;
    }

    // Создание выходной директории
    fs::create_directories(OUTPUT_DIR);
    cout << "Output directory created: " << OUTPUT_DIR << endl;

    // Создание сокета
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        cerr << "Failed to create socket" << endl;
        closeSockets();
        return 1;
    }
    SocketWrapper socketWrapper(sock);

    // Настройка адреса для привязки
    sockaddr_in localAddr;
    memset(&localAddr, 0, sizeof(localAddr));
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = htons(port);
    localAddr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, (sockaddr*)&localAddr, sizeof(localAddr)) < 0) {
        cerr << "Failed to bind socket" << endl;
        closeSockets();
        return 1;
    }

    cout << "Receiver started on port " << port << ". Waiting for data..." << endl;

    vector<ReceivedFile> receivedFiles;
    bool receiving = true;
    auto startTime = chrono::steady_clock::now();
    uint32_t lastSeqNum = 0;

    while (receiving) {
        vector<uint8_t> packet;
        sockaddr_in srcAddr;

        if (!receivePacket(sock, packet, srcAddr)) {
            continue;
        }

        // Преобразуем пакет в строку для проверки управляющих сигналов
        string packetStr(reinterpret_cast<const char*>(packet.data()), packet.size());

        // Обрабатываем управляющие сигналы
        if (packetStr.find("START_TRANSFER_") == 0) {
            cout << "\nReceived START signal from "
                 << inet_ntoa(srcAddr.sin_addr) << endl;
            continue;
        } else if (packetStr.find("END_TRANSFER_") == 0) {
            cout << "\nReceived END signal. Finishing reception..." << endl;
            receiving = false;
            break;
        } else if (packetStr.find("TRANSFER_COMPLETE_") == 0) {
            cout << "\nReceived COMPLETE signal. Transfer finished." << endl;
            receiving = false;
            break;
        }

        // Проверяем, является ли пакет манифестом
        if (packetStr.find("{\"type\":\"manifest\"") == 0) {
            if (processManifest(packetStr, receivedFiles)) {
                cout << "Manifest processed successfully" << endl;
            } else {
                cerr << "Failed to process manifest" << endl;
            }
            continue;
        }

        // Обрабатываем обычный пакет данных
        if (processDataPacket(packet, receivedFiles)) {
            lastSeqNum++;

            // Обновляем прогресс каждые 5 секунд
            auto now = chrono::steady_clock::now();
            auto elapsed = chrono::duration_cast<chrono::seconds>(now - startTime).count();
            if (elapsed % 5 == 0) { // Обновляем каждые 5 секунд
                uint64_t totalReceived = 0;
                for (const auto& file : receivedFiles) {
                    totalReceived += file.size;
                }
                cout << "\rProgress: " << lastSeqNum << " packets received, "
                    << receivedFiles.size() << " files, "
                    << formatBytes(totalReceived) << " total" << flush;
            }
        }
    }

    // Финальная проверка целостности файлов
    cout << "\n\nTransfer completed. Verifying file integrity..." << endl;
    uint64_t totalSize = 0;

    for (auto& file : receivedFiles) {
        if (file.isDir) continue;

        // Проверяем, все ли чанки получены
        bool allChunksReceived = true;
        for (bool chunkReceived : file.receivedChunks) {
            if (!chunkReceived) {
                allChunksReceived = false;
                break;
            }
        }

        if (allChunksReceived) {
            // Проверяем CRC файла
            uint32_t fileCRC = computeFileCRC32(file.absPath);
            if (fileCRC == file.crc32) {
                cout << "✓ File " << file.relPath << ": OK (CRC matches)" << endl;
                totalSize += file.size;
            } else {
                cout << "✗ File " << file.relPath
                    << ": FAILED (CRC mismatch: got " << fileCRC
            << ", expected " << file.crc32 << ")" << endl;
            }
        } else {
            cout << "✗ File " << file.relPath
                << ": INCOMPLETE (missing chunks)" << endl;
        }
    }

    auto totalTime = chrono::steady_clock::now() - startTime;
    double seconds = chrono::duration_cast<chrono::duration<double>>(totalTime).count();

    cout << "\n--- RECEIVER SUMMARY ---" << endl;
    cout << "Total time: " << seconds << " seconds" << endl;
    cout << "Average speed: " << formatSpeed(totalSize / seconds) << endl;
    cout << "Packets received: " << lastSeqNum << endl;
    cout << "Files received: " << receivedFiles.size() << endl;
    cout << "Total size: " << formatBytes(totalSize) << endl;
    cout << "Data saved to directory: " << OUTPUT_DIR << endl;

    closeSockets();
    return 0;
}