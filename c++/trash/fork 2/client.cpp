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
#include <map>
#include <unordered_map>

#if defined(_WIN32) || defined(_WIN64)
#define NOMINMAX
#include <winsock2.h>  // Обязательно первым для Windows
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef int socklen_t;
#include <stddef.h>  // для ptrdiff_t
typedef ptrdiff_t ssize_t;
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
#include <filesystem>
namespace fs = std::filesystem;
#endif

#endif // FS_COMPATIBILITY
// ---------------------------------------------------------

using namespace std;

// Структура заголовка пакета (должна совпадать с сервером)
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

// Структура записи манифеста
struct Entry {
    string relPath;
    bool isDir;
    uint64_t size;
    uint32_t crc32;
};

// Константы

static const string OUTPUT_DIR = "Out";
static const int BUFFER_SIZE = 8192;
static const int CHUNK_SIZE = 1300;
static const uint32_t MAGIC = 0x44415441;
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

// CRC32 (должен совпадать с сервером)
static uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    crc = ~crc; // начальное инвертирование
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1) crc = (crc >> 1) ^ 0xEDB88320;
            else crc >>= 1;
        }
    }
    return ~crc; // финальное инвертирование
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

// Инициализация сокетов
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

// Создание директорий рекурсивно
static bool createDirectories(const string& path) {
    try {
        fs::create_directories(fs::path(path));
        return true;
    }
    catch (...) {
        return false;
    }
}

// Парсинг uint16_t из строки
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

// Форматирование размера в читаемый вид
static string formatBytes(uint64_t bytes) {
    const char* units[] = { "B", "KB", "MB", "GB" };
    int i = 0;
    double size = bytes;
    while (size >= 1024 && i < 3) {
        size /= 1024.0;
        i++;
    }
    stringstream ss;
    ss << fixed << setprecision(2) << size << " " << units[i];
    return ss.str();
}


static bool parseManifest(const string& manifestJson, vector<Entry>& entries)
{
    // Ожидаемый формат: {"entries":[{"name":"file1.txt","type":"file","size":1024,"crc32":12345},...]}
    size_t pos = manifestJson.find("\"entries\":");
    if (pos == string::npos) return false;

    pos = manifestJson.find('[', pos);
    if (pos == string::npos) return false;

    while (pos < manifestJson.size())
    {
        pos = manifestJson.find('{', pos);
        if (pos == string::npos) break;

        Entry e;
        size_t end = manifestJson.find('}', pos);
        if (end == string::npos) break;

        string item = manifestJson.substr(pos + 1, end - pos - 1);

        // Парсим поле "name"
        size_t namePos = item.find("\"name\":");
        if (namePos != string::npos) {
            size_t start = item.find('"', namePos + 7) + 1;
            size_t finish = item.find('"', start);
            if (start != string::npos && finish != string::npos && start < finish) {
                e.relPath = item.substr(start, finish - start);
            }
        }

        // Парсим поле "type"
        size_t typePos = item.find("\"type\":");
        if (typePos != string::npos) {
            size_t start = item.find('"', typePos + 7) + 1;
            size_t finish = item.find('"', start);
            if (start != string::npos && finish != string::npos && start < finish) {
                string type = item.substr(start, finish - start);
                e.isDir = (type == "dir");
            }
        }

        // Для файлов парсим "size" и "crc32"
        if (!e.isDir)
        {
            // Парсим "size"
            size_t sizePos = item.find("\"size\":");
            if (sizePos != string::npos)
            {
                size_t start = sizePos + 8; // после "size":"
                size_t finish = item.find(',', start);
                if (finish == string::npos) finish = item.find('}', start);
                if (start < finish) {
                    try
                    {
                        e.size = stoull(item.substr(start, finish - start));
                    }
                    catch (...)
                    {
                        return false;
                    }
                }
            }

            // Парсим "crc32"
            size_t crcPos = item.find("\"crc32\":");
            if (crcPos != string::npos)
            {
                size_t start = crcPos + 8; // после "crc32":"
                size_t finish = item.find(',', start);
                if (finish == string::npos) finish = item.find('}', start);
                if (start < finish)
                {
                    try
                    {
                        e.crc32 = stoul(item.substr(start, finish - start));
                    }
                    catch (...)
                    {
                        return false;
                    }
                }
            }
            else {
                e.size = 0;
                e.crc32 = 0;
            }
            entries.push_back(e);
            pos = end + 1; // переходим к следующему элементу
        } // конец while (обработка всех элементов массива)
    } // ЗАКРЫВАЮЩАЯ СКОБКА: конец блока if (!e.isDir)
    return !entries.empty(); // успех, если есть хотя бы одна запись
} // конец функции parseManifest

int main(int argc, char** argv)
{
    string portStr;
    for (int i = 1; i < argc; ++i) 
    {
        string a = argv[i];
        if (a == "--port" && i + 1 < argc) portStr = argv[++i];
    }

    if (portStr.empty())
    {
        fprintf(stderr, "Usage: receiver --port <port>\n");
        return 1;
    }

    uint16_t port;
    if (!parseUint16(portStr, port))
    {
        fprintf(stderr, "Invalid port: %s\n", portStr.c_str());
        return 1;
    }

    if (!fs::exists(OUTPUT_DIR))
    {
        fs::create_directory(OUTPUT_DIR);
    }

    if (!initSockets())
    {
        fprintf(stderr, "Failed to initialize sockets.\n");
        return 1;
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0)
    {
        perror("socket");
        closeSockets();
        return 1;
    }

    sockaddr_in localAddr;
    memset(&localAddr, 0, sizeof(localAddr));
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = htons(port);
    localAddr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, (struct sockaddr*)&localAddr, sizeof(localAddr)) < 0)
    {
        perror("bind");
        closeSocketAuto(sock);
        closeSockets();
        return 1;
    }

    cout << "Receiver started on port " << port << ". Waiting for data..." << endl;

    vector<Entry> entries;
    bool manifestReceived = false;
    unordered_map<string, ofstream*> openFiles;
    uint32_t expectedSeqNum = 0;

    char buffer[BUFFER_SIZE];
    sockaddr_in senderAddr;
    socklen_t senderLen = sizeof(senderAddr);

    while (true)
    {
        ssize_t received = recvfrom(sock, buffer, sizeof(buffer), 0, (struct sockaddr*)&senderAddr, &senderLen);
        if (received <= 0) continue;

        cout << "DEBUG: Received " << received << " bytes (packet "
            << *reinterpret_cast<uint32_t*>(buffer + 4) << ")" << endl;

        // Проверка минимального размера пакета
        if (static_cast<size_t>(received) < sizeof(DataPacketHeader))
        {
            continue;
        }

        DataPacketHeader* header = reinterpret_cast<DataPacketHeader*>(buffer);
        uint32_t magic = ntohl(header->magic);

        // Обработка специального сообщения о завершении
        if (received == 4 && magic == 0x444F4E45)
        { // "DONE"
            cout << "\nTransfer completed successfully!" << endl;
            break;  // Выход из цикла при получении сигнала завершения
        }

        if (magic != 0x44415441) 
        {
            continue;
        }

        // Расчёт CRC
        uint32_t calculatedCRC = crc32_update(0xFFFFFFFF,
            reinterpret_cast<const uint8_t*>(buffer), static_cast<size_t>(received)) ^ 0xFFFFFFFF;
        uint32_t expectedCRC = ntohl(header->crc32);

        cout << "DEBUG: Packet " << ntohl(header->seq_num)
            << ", calculated CRC: " << calculatedCRC
            << ", expected CRC: " << expectedCRC << endl;

        if (calculatedCRC != expectedCRC)
        {
            cerr << "CRC mismatch for packet " << ntohl(header->seq_num) << endl;
            continue;
        }

        // Обработка манифеста (пакет 0)
        if (!manifestReceived && ntohl(header->seq_num) == 0) {
            string manifestJson(buffer + sizeof(DataPacketHeader),
                received - sizeof(DataPacketHeader));
            if (parseManifest(manifestJson, entries)) {
                manifestReceived = true;
                cout << "Manifest received. " << entries.size() << " entries." << endl;

                // Создаём все директории внутри Out/
                for (const auto& e : entries) {
                    if (e.isDir) {
                        fs::path fullPath = fs::path(OUTPUT_DIR) / e.relPath;
                        if (!fs::exists(fullPath)) {
                            fs::create_directories(fullPath);
                        }
                    }
                }  // ЗАКРЫТИЕ БЛОКА for (const auto& e : entries)
                expectedSeqNum = 1; // Следующий ожидаемый номер пакета
                continue;
            }  // ЗАКРЫТИЕ БЛОКА if (parseManifest(...))
        }

            // Пропускаем пакеты с неправильным номером последовательности
            if (ntohl(header->seq_num) != expectedSeqNum) {
                cout << "Skipping packet " << ntohl(header->seq_num)
                    << " (expected " << expectedSeqNum << ")" << endl;
                continue;
            }
            expectedSeqNum++;

            // Извлекаем имя файла
            const char* nameStart = buffer + sizeof(DataPacketHeader);
            string fileName(nameStart, ntohs(header->name_len));

            // Формируем полный путь в папке Out
            fs::path fullPath = fs::path(OUTPUT_DIR) / fileName;

            // Создаём директории, если нужно
            if (!createDirectories(fullPath.parent_path().string())) {
                cerr << "Failed to create directories for: " << fullPath.string() << endl;
                continue;
            }

            // Открываем файл для дозаписи
            ofstream* fileStream = nullptr;
            auto it = openFiles.find(fileName);
            if (it != openFiles.end()) {
                fileStream = it->second;
            }
            else {
                fileStream = new ofstream(fullPath.string(), ios::binary | ios::app);
                openFiles[fileName] = fileStream;
            }

            // Записываем данные
            const char* dataStart = nameStart + ntohs(header->name_len);
            size_t dataSize = ntohl(header->chunk_size);
            fileStream->write(dataStart, dataSize);

            cout << "Successfully wrote " << dataSize << " bytes to " << fullPath.string() << endl;
    }  // КОНЕЦ БЛОКА while (true)
}