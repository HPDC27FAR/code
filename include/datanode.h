#pragma once

#include "metadata.h"
#include <filesystem>
#include <unistd.h>
#include <chrono>
#include <mutex>
#include <asio.hpp>
#include <fstream>
#include <ylt/coro_rpc/coro_rpc_client.hpp>
#include <ylt/coro_rpc/coro_rpc_server.hpp>

namespace ECProject
{
  class Datanode
  {
  public:
    Datanode(std::string ip, int port);
    ~Datanode();
    void run();

    bool checkalive();

    void handle_set(std::string src_ip, int src_port, bool ispull);

    void handle_get_range(std::string key, size_t key_len,
                          size_t value_offset, size_t value_len);

    void handle_delete(std::string block_key);

  private:
    void write_payload(asio::ip::tcp::socket &socket, const char *data, size_t bytes);
    bool store_data(std::string& key, std::string& value, size_t value_size);
    bool access_data_range(std::string& key, std::string& value,
                           size_t value_offset, size_t value_size);
    std::unique_ptr<coro_rpc::coro_rpc_server> rpc_server_{nullptr};
    std::string ip_;
    int port_;
    int port_for_transfer_data_;
    asio::io_context io_context_{};
    asio::ip::tcp::acceptor acceptor_;
    std::mutex bandwidth_mutex_;
    std::chrono::steady_clock::time_point bandwidth_ready_{};
  };
}
