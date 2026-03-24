#include "general.h"
#include "function_client.h"

int main(int argc, char* argv[])
{
    int port = Client::DEFAULT_PORT;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-port") {
            port = std::stoi(argv[++i]);
        }
    }

    std::cout << "File Receiver started\n";
    Client::receive_file(port);

    return 0;
}