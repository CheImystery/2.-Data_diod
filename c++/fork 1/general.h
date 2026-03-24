#ifndef GENERAL_H_
#define GENERAL_H_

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

#if defined(_WIN32) || defined(_WIN64)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#define closesocket close
#endif

namespace fs = std::filesystem;

namespace General
{
    const int PROGRESS_BAR_WIDTH = 20;

    std::string format_size(size_t bytes);
    std::string draw_progress_bar(double progress);
}

#endif