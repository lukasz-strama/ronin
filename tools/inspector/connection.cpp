#include "connection.hpp"

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

using nlohmann::json;
using namespace std::chrono_literals;

Connection::Connection(std::string path) : path_(std::move(path)) {}

Connection::~Connection()
{
    close();
}

void Connection::close()
{
    if (socket_ >= 0)
        ::close(socket_);
    socket_ = -1;
    connecting_ = false;
    input_.clear();
    output_.clear();
    retry_ = std::chrono::steady_clock::now() + 750ms;
}

void Connection::start()
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path_.size() >= sizeof(address.sun_path))
    {
        close();
        return;
    }
    std::memcpy(address.sun_path, path_.c_str(), path_.size() + 1);
    socket_ = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (socket_ < 0)
    {
        close();
        return;
    }
    if (connect(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
    {
        if (errno == EINPROGRESS)
            connecting_ = true;
        else
            close();
    }
}

std::uint64_t Connection::send(json request)
{
    if (!connected())
        return 0;
    auto seq = nextSequence_++;
    request["v"] = 1;
    request["seq"] = seq;
    std::string line = request.dump(-1, ' ', false, json::error_handler_t::replace);
    if (line.size() >= 8192 || line.size() + output_.size() + 1 > 65536)
        return 0;
    output_.append(line);
    output_.push_back('\n');
    return seq;
}

void Connection::poll(const std::function<void(json)>& onMessage)
{
    if (socket_ < 0)
    {
        if (std::chrono::steady_clock::now() >= retry_)
            start();
        if (socket_ < 0)
            return;
    }
    if (connecting_)
    {
        pollfd fd{socket_, POLLOUT, 0};
        if (::poll(&fd, 1, 0) <= 0)
            return;
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(socket_, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error)
        {
            close();
            return;
        }
        connecting_ = false;
    }

    if (!output_.empty())
    {
        ssize_t size = ::send(socket_, output_.data(), output_.size(), MSG_NOSIGNAL);
        if (size > 0)
            output_.erase(0, static_cast<size_t>(size));
        else if (size < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        {
            close();
            return;
        }
    }

    char buffer[16384];
    for (int i = 0; i < 8; ++i)
    {
        ssize_t size = recv(socket_, buffer, sizeof(buffer), 0);
        if (size <= 0)
        {
            if (!size || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                close();
            return;
        }

        input_.append(buffer, static_cast<size_t>(size));
        size_t begin = 0;
        for (size_t end; (end = input_.find('\n', begin)) != std::string::npos; begin = end + 1)
        {
            auto message = json::parse(input_.begin() + static_cast<std::ptrdiff_t>(begin),
                                       input_.begin() + static_cast<std::ptrdiff_t>(end), nullptr, false);
            if (message.is_object() && message.contains("v") && message["v"] == 1)
                onMessage(std::move(message));
        }
        input_.erase(0, begin);
        if (input_.size() > 256 * 1024)
        {
            close();
            return;
        }
    }
}
