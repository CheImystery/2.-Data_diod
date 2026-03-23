// client_vs.cpp
// UDP-приемник, MSVC/MSYS, с прогресс-баром и прослушиванием конкретного IP

#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include <filesystem>
#include <chrono>

#if defined(_WIN32) || defined(_WIN64)
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

#include <cstring>
namespace fs = std::filesystem;
using namespace std;

// Безопасное создание директории
static bool ensureDir(const string& path) {
    try {
        if (!fs::exists(path)) fs::create_directories(path);
        return true;
    } catch (...) { return false; }
}

// Парсинг манифеста (оставлен как у вас: ожидается формат с "files" и {name, size})
static bool parseManifest(const string& s, vector<pair<string, uint64_t>>& out) {
    auto posFiles = s.find("\"files\"");
    if (posFiles == string::npos) return false;
    auto posOpen = s.find('[', posFiles);
    auto posClose = s.find(']', posOpen);
    if (posOpen == string::npos || posClose == string::npos) return false;
    string items = s.substr(posOpen + 1, posClose - posOpen - 1);

    size_t p = 0;
    while (p < items.size()) {
        auto start = items.find('{', p);
        if (start == string::npos) break;
        auto end = items.find('}', start);
        if (end == string::npos) break;
        string it = items.substr(start + 1, end - start - 1);

        string name;
        auto posName = it.find("\"name\"");
        if (posName != string::npos) {
            auto colon = it.find(':', posName);
            if (colon != string::npos) {
                auto q1 = it.find('"', colon);
                if (q1 != string::npos) {
                    auto q2 = it.find('"', q1 + 1);
                    if (q2 != string::npos) {
                        name = it.substr(q1 + 1, q2 - q1 - 1);
                    }
                }
            }
        }
        uint64_t size = 0;
        auto posSize = it.find("\"size\"");
        if (posSize == string::npos) posSize = it.find("size");
        if (posSize != string::npos) {
            auto colon = it.find(':', posSize);
            if (colon != string::npos) {
                auto numStart = it.find_first_of("0123456789", colon);
                if (numStart != string::npos) {
                    auto numEnd = numStart;
                    while (numEnd < it.size() && isdigit((unsigned char)it[numEnd])) numEnd++;
                    size = stoull(it.substr(numStart, numEnd - numStart));
                }
            }
        }

        if (!name.empty()) out.emplace_back(name, size);
        p = end + 1;
    }
    return true;
}

static bool initSockets() {
#if defined(_WIN32) || defined(_WIN64)
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

static void cleanupSockets() {
#if defined(_WIN32) || defined(_WIN64)
    WSACleanup();
#else
    // nothing
#endif
}

// Привязку к конкретному IP добавим через опцию --listen-ip
static string listenIp;

// Прогресс-бар и форматирование байтов
static string formatBytes(uint64_t bytes) {
    const char* suffixes[] = {"B","KB","MB","GB","TB"};
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    char buf[64];
    snprintf(buf, sizeof(buf), "%.2f %s", v, suffixes[i]);
    return string(buf);
}

static string progressBar(uint64_t received, uint64_t total, unsigned int width = 40) {
    string bar;
    if (total == 0) {
        bar = string(width, '=');
        return "[" + bar + "] 0%";
    }
    unsigned int filled = (unsigned int)((double)received / (double)total * width);
    if (filled > width) filled = width;
    bar.assign(filled, '=');
    bar.append(width - filled, ' ');
    int percent = (int)((double)received / (double)total * 100.0);
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "] %3d%%", percent);
    return "[" + bar + tmp;
}

// ------------ Служебные структуры ----------------
struct FileState {
    uint64_t size;
    uint64_t received;
    string path;
    bool opened;
    ofstream ofs;
    uint64_t lastPercent;
    chrono::steady_clock::time_point lastPrint;
};

int main(int argc, char** argv) {
    string portStr, outputDir;
    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if (a == "--port" && i + 1 < argc) portStr = argv[++i];
        else if (a == "--output-dir" && i + 1 < argc) outputDir = argv[++i];
        else if (a == "--listen-ip" && i + 1 < argc) listenIp = argv[++i];
    }
    if (portStr.empty()) {
        fprintf(stderr, "Usage: client --port <port> [--output-dir <dir>] [--listen-ip <ip>]\n");
        return 1;
    }
    uint16_t port = static_cast<uint16_t>(stoi(portStr));
    if (outputDir.empty()) outputDir = "./output";

    if (!ensureDir(outputDir)) {
        fprintf(stderr, "Failed to create output directory: %s\n", outputDir.c_str());
        return 1;
    }

    if (!initSockets()) {
        fprintf(stderr, "Failed to init sockets\n");
        return 1;
    }

#if defined(_WIN32) || defined(_WIN64)
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#else
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#endif
    if (sock < 0) {
        perror("socket");
        cleanupSockets();
        return 1;
    }

    struct sockaddr_in localAddr;
    memset(&localAddr, 0, sizeof(localAddr));
    localAddr.sin_family = AF_INET;
    // Привязка к конкретному IP (или INADDR_ANY, если IP не указан)
    localAddr.sin_port = htons(port);
    if (listenIp.empty()) {
        localAddr.sin_addr.s_addr = INADDR_ANY;
    } else {
        struct in_addr inaddr;
        int rv = inet_pton(AF_INET, listenIp.c_str(), &inaddr);
        if (rv != 1) {
            fprintf(stderr, "Invalid listen IP: %s\n", listenIp.c_str());
            closesocket(sock);
            cleanupSockets();
            return 1;
        }
        localAddr.sin_addr = inaddr;
    }

    if (bind(sock, (struct sockaddr*)&localAddr, sizeof(localAddr)) < 0) {
        perror("bind");
        closesocket(sock);
        cleanupSockets();
        return 1;
    }

    cout << "Client ready on (" << listenIp << " ? :" << port << ")" << endl;

    bool manifestReceived = false;
    vector<pair<string, uint64_t>> filesList;

    unordered_map<string, FileState> files; // key = file path relative to outputDir

    const int BUF_SIZE = 65535;
    char buf[BUF_SIZE];

    while (true) {
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        int n = recvfrom(sock, buf, BUF_SIZE, 0, (struct sockaddr*)&from, &fromlen);
        if (n <= 0) continue;
        string data(buf, buf + n);

        if (!manifestReceived) {
            vector<string> tmpDirs;
            if (parseManifest(data, filesList)) {
                // Подготовим директории и файлы
                for (auto& pr : filesList) {
                    string name = pr.first;
                    uint64_t size = pr.second;
                    fs::path fpath = fs::path(outputDir) / name;
                    fs::path parent = fpath.parent_path();
                    if (!parent.empty()) fs::create_directories(parent);
                    std::ofstream ofs(fpath.string(), std::ios::binary | std::ios::trunc);
                    ofs.close();

                    FileState st;
                    st.size = size;
                    st.received = 0;
                    st.path = fpath.string();
                    st.opened = false;
                    st.ofs.clear();
                    st.lastPercent = 0;
                    st.lastPrint = chrono::steady_clock::now();
                    files.emplace(name, move(st));
                }
                cout << "Manifest received: " << filesList.size() << " files expected" << endl;
                manifestReceived = true;
            } else {
                continue;
            }
            continue;
        }

        if (data.rfind("DONE\n", 0) == 0 || data == "DONE") {
            cout << "Transfer finished (DONE)." << endl;
            break;
        }

        auto posNL = data.find('\n');
        if (posNL == string::npos) continue;

        string header = data.substr(0, posNL);
        string payload = data.substr(posNL + 1);

        // Ожидаем формат DATA|<name_len>|<name>|<offset>|<chunkSize>
        if (header.rfind("DATA|", 0) != 0) continue;

        // Парсинг header
        size_t p = 5; // после "DATA|"
        auto nextSep = header.find('|', p);
        if (nextSep == string::npos) continue;
        string nameLenStr = header.substr(p, nextSep - p);
        uint64_t nameLen = 0;
        try { nameLen = std::stoull(nameLenStr); } catch (...) { continue; }

        p = nextSep + 1;
        if (p > header.size()) continue;
        nextSep = header.find('|', p);
        if (nextSep == string::npos) continue;
        string fname = header.substr(p, nextSep - p);
        if (fname.size() != (size_t)nameLen) {
            // длина имени не совпала; продолжим всё равно
        }

        p = nextSep + 1;
        if (p > header.size()) continue;
        nextSep = header.find('|', p);
        if (nextSep == string::npos) continue;
        string offStr = header.substr(p, nextSep - p);
        uint64_t offset = 0;
        try { offset = std::stoull(offStr); } catch (...) { continue; }

        p = nextSep + 1;
        if (p > header.size()) continue;
        string chunkStr = header.substr(p);
        uint64_t chunkSize = 0;
        try { chunkSize = std::stoull(chunkStr); } catch (...) { chunkSize = payload.size(); }

        if (fname.empty()) continue;

        auto it = files.find(fname);
        if (it == files.end()) continue;

        FileState& st = it->second;
        if (!st.opened) {
            // Открываем файл под запись
            st.ofs.open(st.path, ios::binary | ios::in | ios::out);
            if (!st.ofs) {
                st.ofs.clear();
                st.ofs.open(st.path, ios::binary | ios::out);
                if (!st.ofs) {
                    cerr << "Cannot open output file: " << st.path << endl;
                    continue;
                }
            }
            st.opened = true;
        }

        st.ofs.seekp((streampos)offset, ios::beg);
        st.ofs.write(payload.data(), (streamsize)payload.size());
        st.ofs.flush();
        st.received += (uint64_t)payload.size();

        // Прогресс-бар для файла
        if (st.size > 0) {
            uint64_t percent = (st.received * 100) / st.size;
            auto now = chrono::steady_clock::now();
            auto elapsedMs = chrono::duration_cast<chrono::milliseconds>(now - st.lastPrint).count();
            if (percent > st.lastPercent && elapsedMs >= 200) {
                string bar = progressBar(st.received, st.size, 40);
                cout << "Progress [" << fname << "]: " << bar
                     << " " << formatBytes(st.received) << " / " << formatBytes(st.size)
                     << " (" << percent << "%)" << endl;
                st.lastPercent = percent;
                st.lastPrint = now;
            }
        }

        if (st.received >= st.size) {
            st.ofs.close();
            st.opened = false;
            cout << "Received file: " << fname << " [" << st.size << " bytes]" << endl;
        }

        bool allDone = true;
        for (auto& kv : files) {
            if (kv.second.received < kv.second.size) { allDone = false; break; }
        }
        if (allDone) {
            cout << "All files received." << endl;
            break;
        }
    }

    // Завершение: закрыть остатки
    for (auto& kv : files) {
        if (kv.second.ofs.is_open()) kv.second.ofs.close();
    }

    closesocket(sock);
    cleanupSockets();
    return 0;
}