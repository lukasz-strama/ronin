#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <nlohmann/json.hpp>

class Connection
{
public:
    explicit Connection(std::string path);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void poll(const std::function<void(nlohmann::json)>& onMessage);
    std::uint64_t send(nlohmann::json request);
    bool connected() const { return socket_ >= 0 && !connecting_; }

private:
    void start();
    void close();

    std::string path_;
    std::string input_, output_;
    std::chrono::steady_clock::time_point retry_{};
    std::uint64_t nextSequence_ = 1;
    int socket_ = -1;
    bool connecting_ = false;
};
