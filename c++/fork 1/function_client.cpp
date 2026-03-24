#include "function_client.h"

void Client::receive_file(int port)
{
#if defined(_WIN32) || defined(_WIN64)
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

    fs::create_directories(OUTPUT_DIR);

    std::cout << "Listening on port " << port << " for incoming files...\n";
    std::cout << "Files will be saved to: " << fs::absolute(OUTPUT_DIR) << "\n\n";

    while (true)
    {
        // Получаем длину пути
        uint32_t path_len;
        recvfrom(sock, (char*)&path_len, sizeof(path_len), 0, (sockaddr*)&client, &client_len);

        // Получаем путь файла
        std::string filename(path_len, '\0');
        recvfrom(sock, filename.data(), path_len, 0, (sockaddr*)&client, &client_len);

        // Получаем размер файла
        size_t file_size;
        recvfrom(sock, (char*)&file_size, sizeof(file_size), 0, (sockaddr*)&client, &client_len);

        // Формируем полный путь: out/исходный/путь/к/файлу
        fs::path full_path = fs::path(OUTPUT_DIR) / filename;

        // Создаём все необходимые поддиректории
        fs::create_directories(full_path.parent_path());

        std::ofstream ofs(full_path, std::ios::binary);
        if (!ofs)
        {
            std::cerr << "Error: Cannot create file " << full_path << "\n";
            continue;
        }

        size_t total_received = 0;
        auto start_time = std::chrono::steady_clock::now();

        std::cout << "Receiving file: " << filename << " (" << General::format_size(file_size) << ")\n";

        while (total_received < file_size)
        {
            auto bytes_received = recvfrom(sock, buffer,
                std::min(CHUNK_SIZE, file_size - total_received),
                0, (sockaddr*)&client, &client_len);

            if (bytes_received > 0)
            {
                ofs.write(buffer, bytes_received);
                
                total_received += bytes_received;
                double progress = (double)total_received / file_size;
                auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>
                    (std::chrono::steady_clock::now() - start_time).count();
                double speed = elapsed > 0 ? (total_received / (elapsed / 1000.0) / 1024) : 0; // КБ/с

                // Отображаем прогресс
                std::cout << "\rProgress: "
                    << General::draw_progress_bar(progress)
                    << " " << General::format_size(total_received) << " | "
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
            << General::format_size(file_size) << " in " << elapsed << " s)\n\n";
    }

    closesocket(sock);
#if defined(_WIN32) || defined(_WIN64)
    WSACleanup();
#endif
}