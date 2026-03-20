// server_vs.cpp
// UDP-сервер, совместимый с MSVC (Visual Studio).
// Требуется: --port <port> --dest-ip <ip> и (--src-dir <path> или --files "<path1>;<path2>")

#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>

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

namespace fs = std::filesystem;
using namespace std;

struct FileInfo {
    string name;
    string path;
    uint64_t size;
};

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

static vector<FileInfo> gatherFromDir(const string& dirPath) {
    vector<FileInfo> res;
    for (auto& p : fs::directory_iterator(dirPath)) {
        if (!p.is_regular_file()) continue;
        FileInfo fi;
        fi.name = p.path().filename().string();
        fi.path = p.path().string();
        fi.size = fs::file_size(p);
        res.push_back(move(fi));
    }
    return res;
}

static vector<FileInfo> gatherFromList(const string& list) {
    vector<FileInfo> res;
    size_t start = 0;
    while (start < list.size()) {
        size_t sep = list.find(';', start);
        string token = list.substr(start, sep == string::npos ? string::npos : sep - start);
        auto ltrim = [](string& s) { s.erase(s.begin(), find_if(s.begin(), s.end(), [](int ch) { return !isspace(ch); })); };
        auto rtrim = [](string& s) { s.erase(find_if(s.rbegin(), s.rend(), [](int ch) { return !isspace(ch); }).base(), s.end()); };
        ltrim(token); rtrim(token);
        if (!token.empty()) {
            FileInfo fi;
            fi.path = token;
            fs::path p(token);
            if (fs::exists(p) && fs::is_regular_file(p)) {
                fi.name = p.filename().string();
                fi.size = fs::file_size(p);
                res.push_back(move(fi));
            }
        }
        if (sep == string::npos) break;
        start = sep + 1;
    }
    return res;
}

static string makeManifestJson(const vector<FileInfo>& files) {
    stringstream ss;
    ss << "{\"type\":\"manifest\",\"files\":[";
    for (size_t i = 0; i < files.size(); ++i) {
        ss << "{\"name\":\"" << jsonEscape(files[i].name)
            << "\",\"size\":" << files[i].size << "}";
        if (i + 1 < files.size()) ss << ",";
    }
    ss << "]}";
    return ss.str();
}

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

int main(int argc, char** argv) {
    string portStr, destIp, srcDir, filesList;
    for (int i = 1; i < argc; ++i) {
        string a = argv[i];
        if (a == "--port" && i + 1 < argc) portStr = argv[++i];
        else if (a == "--dest-ip" && i + 1 < argc) destIp = argv[++i];
        else if (a == "--src-dir" && i + 1 < argc) srcDir = argv[++i];
        else if (a == "--files" && i + 1 < argc) filesList = argv[++i];
    }
    if (portStr.empty() || destIp.empty() || (srcDir.empty() == filesList.empty())) {
        fprintf(stderr, "Usage: server --port <port> --dest-ip <ip> [--src-dir <dir> | --files \"p1;p2\"]\n");
        return 1;
    }
    uint16_t port = static_cast<uint16_t>(stoi(portStr));

    vector<FileInfo> srcFiles;
    if (!srcDir.empty()) {
        srcFiles = gatherFromDir(srcDir);
    }
    else {
        srcFiles = gatherFromList(filesList);
    }
    if (srcFiles.empty()) {
        fprintf(stderr, "No files to send. Exiting.\n");
        return 1;
    }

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
    memset(&destAddr, 0, sizeof(destAddr));
    destAddr.sin_family = AF_INET;
    destAddr.sin_port = htons(port);
#if defined(_WIN32) || defined(_WIN64)
    InetPtonA(AF_INET, destIp.c_str(), &destAddr.sin_addr);
#else
    if (inet_pton(AF_INET, destIp.c_str(), &destAddr.sin_addr) <= 0) {
        perror("inet_pton");
        close(sock); closeSockets();
        return 1;
    }
#endif

    string manifest = makeManifestJson(srcFiles);
    sendto(sock, manifest.data(), manifest.size(), 0,
        (struct sockaddr*)&destAddr, sizeof(destAddr));

    const size_t CHUNK_SIZE = 1024;
    char buffer[CHUNK_SIZE];
    for (const auto& f : srcFiles) {
        ifstream in(f.path, ios::binary);
        if (!in) {
            cerr << "Cannot open " << f.path << endl;
            continue;
        }
        uint64_t offset = 0;
        while (in) {
            in.read(buffer, CHUNK_SIZE);
            streamsize n = in.gcount();
            if (n <= 0) break;
            string header = "DATA " + f.name + " " + to_string(offset) + " " + to_string(static_cast<uint64_t>(n)) + "\n";
            string payload = header;
            payload.append(buffer, static_cast<size_t>(n));

            sendto(sock, payload.data(), payload.size(), 0,
                (struct sockaddr*)&destAddr, sizeof(destAddr));

            offset += static_cast<uint64_t>(n);
        }
        in.close();
    }

    const char* done = "DONE\n";
    sendto(sock, done, strlen(done), 0, (struct sockaddr*)&destAddr, sizeof(destAddr));

    closesocket(sock);
    closeSockets();

    return 0;
}