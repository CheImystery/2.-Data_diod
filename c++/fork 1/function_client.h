#ifndef FUNCTION_CLIENT_H_
#define FUNCTION_CLIENT_H_

#include "general.h"

namespace Client
{
    const int DEFAULT_PORT = 9000;
    const std::string DEFAULT_IP = "127.0.0.1";
    const size_t CHUNK_SIZE = 1972; // MTU 1500 - заголовки
    const std::string OUTPUT_DIR = "out";

    void receive_file(int port);
}

#endif