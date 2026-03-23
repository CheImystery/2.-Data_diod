#define NOMINMAX
#include <iostream>
#include <sstream>
#include <fstream>
#include <string>
#include <vector>
#include <cstring>
#include <chrono>
#include <iomanip>
#include <filesystem>
#include <algorithm>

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
const std::string OUTPUT_DIR = "out"; // Папка для сохранения файлов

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

void receive_file(int port) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(port);
    server.sin_addr.s_addr = INADDR_ANY;

    bind(sock, (sockaddr*)&server, sizeof(server));

    char buffer[CHUNK_SIZE];
    sockaddr_in client{};
    int client_len = sizeof(client);

    // Создаём папку out, если её нет
    fs::create_directories(OUTPUT_DIR);

    std::cout << "Listening on port " << port << " for incoming files...\n";
    std::cout << "Files will be saved to: " << fs::absolute(OUTPUT_DIR) << "\n\n";

    while (true) {
        // Получаем длину пути
        uint32_t path_len;
        recvfrom(sock, (char*)&path_len, sizeof(path_len), 0,
            (sockaddr*)&client, &client_len);

        // Получаем путь файла
        std::string filename(path_len, '\0');
        recvfrom(sock, filename.data(), path_len, 0,
            (sockaddr*)&client, &client_len);

        // Получаем размер файла
        size_t file_size;
        recvfrom(sock, (char*)&file_size, sizeof(file_size), 0,
            (sockaddr*)&client, &client_len);

        std::cout << "Receiving file: " << filename
            << " (" << format_size(file_size) << ")\n";

        // Формируем полный путь: out/исходный/путь/к/файлу
        fs::path full_path = fs::path(OUTPUT_DIR) / filename;

        // Создаём все необходимые поддиректории
        fs::create_directories(full_path.parent_path());

        std::ofstream ofs(full_path, std::ios::binary);
        if (!ofs) {
            std::cerr << "Error: Cannot create file " << full_path << "\n";
            continue;
        }

        size_t total_received = 0;
        auto start_time = std::chrono::steady_clock::now();

        while (total_received < file_size) {
            auto bytes_received = recvfrom(sock, buffer,
                std::min(CHUNK_SIZE, file_size - total_received),
                0, (sockaddr*)&client, &client_len);

            if (bytes_received > 0) {
                ofs.write(buffer, bytes_received);
                total_received += bytes_received;

                double progress = (double)total_received / file_size;
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time).count();
                double speed = elapsed > 0 ? (total_received / (elapsed / 1000.0) / 1024) : 0; // КБ/с

                // Отображаем прогресс
                std::cout << "\rProgress: "
                    << draw_progress_bar(progress)
                    << " " << format_size(total_received) << " | "
                    << std::fixed << std::setprecision(1)
                    << (progress * 100) << "% | "
                    << std::setprecision(1) << speed << " KB/s"
                    << std::flush;
            }
        }

        ofs.close();

        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start_time).count();

        std::cout << "\nFile " << filename << " received successfully! ("
            << format_size(file_size) << " in " << elapsed << "s)\n\n";
    }

    closesocket(sock);
#ifdef _WIN32
    WSACleanup();
#endif
}

int main(int argc, char* argv[]) {
    int port = DEFAULT_PORT;

    // Парсинг аргументов командной строки
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-port") {
            port = std::stoi(argv[++i]);
        }
    }

    std::cout << "File Receiver started\n";
    receive_file(port);

    return 0;
}