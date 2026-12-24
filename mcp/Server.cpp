#include "Server.h"

#include <utility>

namespace deejai::mcp
{
struct Server::Impl
{
    std::string url, token;
};

Server::Server(std::unique_ptr<Impl> impl) : impl_(std::move(impl))
{
}
Server::~Server() = default;

std::unique_ptr<Server> Server::start(Options)
{
    return nullptr;
}

const std::string &Server::url() const
{
    return impl_->url;
}
const std::string &Server::token() const
{
    return impl_->token;
}

void Server::openRequest()
{
}
void Server::closeRequest()
{
}
} // namespace deejai::mcp
