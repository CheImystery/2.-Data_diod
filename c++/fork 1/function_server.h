#ifndef FUNCTION_SERVER_H_
#define FUNCTION_SERVER_H_

#include "general.h"

namespace Server
{
    const int DEFAULT_PORT = 9000;
    const std::string DEFAULT_IP = "127.0.0.1";
    const size_t CHUNK_SIZE = 1972; // MTU 1500

    void collect_files(const std::string& path, std::vector<std::string>& files);
    void send_file(const std::string& ip, int port, const std::string& file_path, int file_number);
}

#endif