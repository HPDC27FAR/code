#pragma once

#include "tinyxml2.h"
#include "metadata.h"
#include "datanode.h"
#include <chrono>
#include <mutex>
#include <shared_mutex>
#include <condition_variable>
#include <ylt/coro_rpc/coro_rpc_client.hpp>
#include <ylt/coro_rpc/coro_rpc_server.hpp>

namespace ECProject
{
  class Proxy
  {
  public:
    Proxy(std::string ip, int port, std::string config_path);
    ~Proxy();
    void run();

    std::string checkalive(std::string msg);

    void encode_and_store_object(PlacementInfo placement);

    void decode_and_get_partial_block(PlacementInfo placement);

    void delete_blocks(DeletePlan);
  private:
    void init_datanodes();
    void write_to_datanode(const char *key, size_t key_len, const char *value, size_t value_len, const char *ip, int port);
    bool read_from_datanode_range(const PlacementInfo &placement, int idx,
                                  char *value);
    size_t read_helper_payload(asio::ip::tcp::socket &socket, char *data,
                               size_t bytes, asio::error_code &error);
    void delete_in_datanode(std::string block_id, const char *ip, int port);

    std::unordered_map<std::string, std::unique_ptr<coro_rpc::coro_rpc_client>> datanodes_;
    std::unique_ptr<coro_rpc::coro_rpc_server> rpc_server_{nullptr};
    int self_cluster_id_ = -1;
    int port_;
    int port_for_transfer_data_;
    std::string ip_;
    std::string config_path_;
    asio::io_context io_context_{};
    asio::ip::tcp::acceptor acceptor_;
    double helper_bandwidth_mibps_;
    std::shared_mutex partial_reads_;
    std::mutex helper_bandwidth_mutex_;
    std::chrono::steady_clock::time_point helper_bandwidth_ready_{};
  };
}
