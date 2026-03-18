// client_vs.cpp
// UDP-клиент, MSVC-совместимый.

#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <filesystem>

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

namespace fs = std::filesystem;
using namespace std;

static bool ensureDir(const string& path) {
    try {
        if (!fs::exists(path)) fs::create_directories(path);
        return true;
    }
    catch (...) { return false; }
}

// Простейший разбор manifest без внешних зависимостей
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
    // ничего
#endif
}

int main(int argc, char** argv) {
    string portStr, outputDir;
    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if (a == "--port" && i + 1 < argc) portStr = argv[++i];
        else if (a == "--output-dir" && i + 1 < argc) outputDir = argv[++i];
    }
    if (portStr.empty()) {
        fprintf(stderr, "Usage: client --port <port> [--output-dir <dir>]\n");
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
    localAddr.sin_addr.s_addr = INADDR_ANY;
    localAddr.sin_port = htons(port);

    if (bind(sock, (struct sockaddr*)&localAddr, sizeof(localAddr)) < 0) {
        perror("bind");
        closesocket(sock);
        cleanupSockets();
        return 1;
    }

    cout << "Client ready on ('0.0.0.0', " << port << ")" << endl;

    bool manifestReceived = false;
    struct FileState {
        uint64_t size;
        uint64_t received;
        string path;
        ofstream ofs;
        bool opened;
    };
    unordered_map<string, FileState> files;

    const int BUF_SIZE = 65535;
    char buf[BUF_SIZE];

    while (true) {
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        int n = recvfrom(sock, buf, BUF_SIZE, 0, (struct sockaddr*)&from, &fromlen);
        if (n <= 0) continue;
        string data(buf, buf + n);

        if (!manifestReceived) {
            vector<pair<string, uint64_t>> filesList;
            if (parseManifest(data, filesList)) {
                for (auto& pr : filesList) {
                    string name = pr.first;
                    uint64_t size = pr.second;
                    string path = (fs::path(outputDir) / name).string();
                    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
                    if (!ofs) {
                        cerr << "Cannot create file: " << path << endl;
                        continue;
                    }
                    ofs.close();
                    files[name] = FileState{ size, 0, path, std::ofstream(path, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc), true };
                }
                cout << "Manifest received: " << filesList.size() << " files expected" << endl;
                manifestReceived = true;
            }
            else {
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

        stringstream hs(header);
        string tag, fname;
        uint64_t offset = 0;
        uint64_t chunkSize = 0;
        hs >> tag >> fname >> offset >> chunkSize;
        if (tag != "DATA" || fname.empty()) continue;

        auto it = files.find(fname);
        if (it == files.end()) continue;

        FileState& st = it->second;
        if (!st.opened) {
            st.ofs.open(st.path, ios::binary | ios::in | ios::out);
            if (!st.ofs) {
                st.ofs.open(st.path, ios::binary | ios::out);
                if (!st.ofs) {
                    cerr << "Cannot open output file: " << st.path << endl;
                    continue;
                }
            }
            st.opened = true;
        }

        st.ofs.seekp(offset);
        st.ofs.write(payload.data(), payload.size());
        st.ofs.flush();
        st.received += payload.size();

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

    for (auto& kv : files) {
        if (kv.second.ofs.is_open()) kv.second.ofs.close();
    }

    closesocket(sock);
    cleanupSockets();
    return 0;
}