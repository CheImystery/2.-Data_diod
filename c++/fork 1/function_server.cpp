#include "function_server.h"

void Server::collect_files(const std::string& path, std::vector<std::string>& files)
{
    try
    {
        fs::path p(path);

        if (fs::exists(p))
        {
            if (fs::is_directory(p))
            {
                for (const auto& entry : fs::recursive_directory_iterator(p))
                {
                    if (fs::is_regular_file(entry.path()))  files.push_back(entry.path().string());
                }
            }
            else if (fs::is_regular_file(p)) files.push_back(p.string());
        }
        else  std::cerr << "Warning: Path does not exist: " << path << "\n";
    }
    catch (const fs::filesystem_error& ex)
    {
        std::cerr << "Error accessing path " << path << ": " << ex.what() << "\n";
    }
}

void Server::send_file(const std::string& ip, int port, const std::string& file_path, int file_number)
{
#if defined(_WIN32) || defined(_WIN64)
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(port);
    int result = inet_pton(AF_INET, ip.c_str(), &server.sin_addr);
    if (result != 1)
    {
        std::cerr << "Error: Invalid IP address: " << ip << "\n";
        closesocket(sock);
#if defined(_WIN32) || defined(_WIN64)
        WSACleanup();
#endif
        return;
    }

    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs)
    {
        std::cerr << "Error: Cannot open file " << file_path << "\n";
        return;
    }

    fs::path full_path(file_path);
    std::string filename = full_path.filename().string();

    uint32_t path_len = static_cast<uint32_t>(filename.length());
    sendto(sock, (char*)&path_len, sizeof(path_len), 0,
        (sockaddr*)&server, sizeof(server));
    sendto(sock, filename.c_str(), path_len, 0,
        (sockaddr*)&server, sizeof(server));

    ifs.seekg(0, std::ios::end);
    size_t file_size = ifs.tellg();
    ifs.seekg(0, std::ios::beg);

    sendto(sock, (char*)&file_size, sizeof(file_size), 0,
        (sockaddr*)&server, sizeof(server));

    std::vector<char> buffer(CHUNK_SIZE);
    size_t total_sent = 0;
    auto start_time = std::chrono::steady_clock::now();

    std::cout<< "Sending file: " << filename << " (" << General::format_size(file_size) << ")\n";

    while (ifs.read(buffer.data(), CHUNK_SIZE) || ifs.gcount() > 0)
    {
        size_t bytes_to_send = ifs.gcount();
        sendto(sock, buffer.data(), bytes_to_send, 0,
            (sockaddr*)&server, sizeof(server));

        total_sent += bytes_to_send;
        double progress = (double)total_sent / file_size;
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_time).count();
        double speed = elapsed > 0 ? (total_sent / (elapsed / 1000.0) / 1024) : 0;

        std::cout << "\rProgress: "
            << General::draw_progress_bar(progress)
            << " " << General::format_size(total_sent) << " | "
            << std::fixed << std::setprecision(1)
            << (progress * 100) << "% | "
            << std::setprecision(1) << speed << " KB/s"
            << std::flush;
    }

    ifs.close();
    
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - start_time).count();

        std::cout << "\nFile " << filename << " sending successfully! ("
            << General::format_size(file_size) << " in " << elapsed << " s)\n\n";

    closesocket(sock);
#if defined(_WIN32) || defined(_WIN64)
    WSACleanup();
#endif
}