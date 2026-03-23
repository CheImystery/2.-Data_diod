#include <iostream>
#include <sstream>
#include <fstream>
#include <string>
#include <vector>
#include <cstring>
#include <chrono>
#include <iomanip>
#include <filesystem>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>  // Обязательно для inet_pton/InetPton
#include <windows.h>
#include <winsock2.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#define closesocket close
#endif

namespace fs = std::filesystem;

const int DEFAULT_PORT = 9000;
const std::string DEFAULT_IP = "127.0.0.1";
const size_t CHUNK_SIZE = 1472; // MTU 1500 - заголовки
const int PROGRESS_BAR_WIDTH = 20;

void collect_files(const std::string& path, std::vector<std::string>& files) {
    try {
        fs::path p(path);

        if (fs::exists(p)) {
            if (fs::is_directory(p)) {
                // Рекурсивный обход директории
                for (const auto& entry : fs::recursive_directory_iterator(p)) {
                    if (fs::is_regular_file(entry.path())) {
                        files.push_back(entry.path().string());
                    }
                }
            }
            else if (fs::is_regular_file(p)) {
                // Если это файл, добавляем его напрямую
                files.push_back(p.string());
            }
        }
        else {
            std::cerr << "Warning: Path does not exist: " << path << "\n";
        }
    }
    catch (const fs::filesystem_error& ex) {
        std::cerr << "Error accessing path " << path << ": " << ex.what() << "\n";
    }
}
// Функция для отрисовки прогресс‑бара (ASCII‑версия)
std::string draw_progress_bar(double progress) {
    int filled = static_cast<int>(PROGRESS_BAR_WIDTH * progress);
    std::string bar = "[";
    for (int i = 0; i < PROGRESS_BAR_WIDTH; ++i) {
        if (i < filled) bar += "=";
        else if (i == filled) bar += ">";
        else bar += " ";
    }
    bar += "]";
    return bar;
}


// Конвертация размера в читаемый формат
std::string format_size(size_t bytes) {
    const char* units[] = { "B", "KB", "MB", "GB" };
    int unit_index = 0;
    double size = bytes;
    while (size >= 1024 && unit_index < 3) {
        size /= 1024;
        ++unit_index;
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << size << " " << units[unit_index];
    return oss.str();
}

void send_file(const std::string& ip, int port, const std::string& file_path, int file_number) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(port);

    // Используем inet_pton с проверкой
    int result = inet_pton(AF_INET, ip.c_str(), &server.sin_addr);
    if (result != 1) {
        std::cerr << "Error: Invalid IP address: " << ip << "\n";
        closesocket(sock);
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }

    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs) {
        std::cerr << "Error: Cannot open file " << file_path << "\n";
        return;
    }

    fs::path full_path(file_path);
    std::string filename = full_path.filename().string();

    // Сначала отправляем длину пути и сам путь
    uint32_t path_len = static_cast<uint32_t>(filename.length());
    sendto(sock, (char*)&path_len, sizeof(path_len), 0,
        (sockaddr*)&server, sizeof(server));
    sendto(sock, filename.c_str(), path_len, 0,
        (sockaddr*)&server, sizeof(server));

    ifs.seekg(0, std::ios::end);
    size_t file_size = ifs.tellg();
    ifs.seekg(0, std::ios::beg);

    // Отправляем размер файла
    sendto(sock, (char*)&file_size, sizeof(file_size), 0,
        (sockaddr*)&server, sizeof(server));

    std::vector<char> buffer(CHUNK_SIZE);
    size_t total_sent = 0;
    auto start_time = std::chrono::steady_clock::now();

    std::cout << file_number << ". Sending " << filename << ": ";

    while (ifs.read(buffer.data(), CHUNK_SIZE) || ifs.gcount() > 0) {
        size_t bytes_to_send = ifs.gcount();
        sendto(sock, buffer.data(), bytes_to_send, 0,
            (sockaddr*)&server, sizeof(server));

        total_sent += bytes_to_send;
        double progress = (double)total_sent / file_size;
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_time).count();
        double speed = elapsed > 0 ? (total_sent / (elapsed / 1000.0) / 1024) : 0; // КБ/с

        // Очищаем строку и рисуем новый прогресс‑бар
        std::cout << "\r" << file_number << ". Sending " << filename << ": "
            << draw_progress_bar(progress)
            << " " << format_size(total_sent) << " | "
            << std::fixed << std::setprecision(1)
            << (progress * 100) << "% | "
            << std::setprecision(1) << speed << " KB/s"
            << std::flush;
    }

    ifs.close();
    closesocket(sock);
#ifdef _WIN32
    WSACleanup();
#endif
    std::cout << "\nFile " << filename << " sent successfully!\n";
}

int main(int argc, char* argv[]) {
    std::string ip = DEFAULT_IP;
    int port = DEFAULT_PORT;
    std::vector<std::string> paths;

    // Парсинг аргументов командной строки
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-ip") {
            ip = argv[++i];
        }
        else if (arg == "-port") {
            port = std::stoi(argv[++i]);
        }
        else {
            paths.push_back(arg);
        }
    }

    if (paths.empty()) {
        std::cerr << "Usage: transmitter -ip <IP> -port <PORT> <path1> [path2] ...\n";
        std::cerr << "Example: transmitter -ip 127.0.0.1 -port 9000 \"D:\\Projects\\file.txt\"\n";
        return 1;
    }

    // Собираем все файлы из указанных путей
    std::vector<std::string> all_files;
    for (const auto& path : paths) {
        collect_files(path, all_files);
    }

    if (all_files.empty()) {
        std::cerr << "No files found in specified paths.\n";
        return 1;
    }

    std::cout << "Found " << all_files.size() << " files to send.\n";

    // Отправляем каждый файл с нумерацией
    for (size_t i = 0; i < all_files.size(); ++i) {
        send_file(ip, port, all_files[i], static_cast<int>(i + 1));
    }

    return 0;
}