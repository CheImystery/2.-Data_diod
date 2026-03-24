#include "general.h"
#include "function_server.h"

int main(int argc, char* argv[])
{
    std::string ip = Server::DEFAULT_IP;
    int port = Server::DEFAULT_PORT;
    std::vector<std::string> paths;

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];

        if (arg == "-ip")        ip = argv[++i];
        else if (arg == "-port") port = std::stoi(argv[++i]);
        else                     paths.push_back(arg);
    }

    if (paths.empty())
    {
        std::cerr << "Usage: transmitter -ip <IP> -port <PORT> <path1> [path2] ...\n";
        std::cerr << "Example: transmitter -ip 127.0.0.1 -port 9000 \"D:\\Projects\\file.txt\"\n";
        return 1;
    }

    std::vector<std::string> all_files;
    for (const auto& path : paths) Server::collect_files(path, all_files);

    if (all_files.empty())
    {
        std::cerr << "No files found in specified paths.\n";
        return 1;
    }

    std::cout << "Found " << all_files.size() << " files to send.\n";

    for (size_t i = 0; i < all_files.size(); ++i) Server::send_file(ip, port, all_files[i], static_cast<int>(i + 1));

    return 0;
}