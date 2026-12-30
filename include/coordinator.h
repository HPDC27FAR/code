#pragma once

#include "tinyxml2.h"
#include "metadata.h"
#include "proxy.h"
#include <mutex>
#include <condition_variable>
#include <ylt/coro_rpc/coro_rpc_client.hpp>
#include <ylt/coro_rpc/coro_rpc_server.hpp>

namespace ECProject
{
  class Coordinator
  {
  public:
    Coordinator(std::string ip, int port, std::string xml_path);
    ~Coordinator();

    void run();

    std::string checkalive(std::string msg);

    void set_erasure_coding_parameters(ParametersInfo paras);

    SetResp request_set(std::vector<std::pair<std::string, size_t>> objects);
    void commit_object(std::vector<std::string> keys, bool commit);

    size_t request_get_partial(std::string key, int block_idx,
                               size_t block_offset, size_t request_len,
                               std::string client_ip, int client_port,
                               DegradeReadPathMode path_mode,
                               std::vector<int> known_stragglers);

    void request_delete_by_stripe(std::vector<unsigned int> stripe_ids);

    std::vector<unsigned int> list_stripes();

    void init_ec_schema(std::string config_file);

  private:

    void init_cluster_info();
    void init_proxy_info();
    void reset_metadata();
    Stripe& new_stripe(size_t block_size, ErasureCode *ec);
    void find_out_stripe_partitions(unsigned int stripe_id);
    void init_placement_info(PlacementInfo &placement, std::string key,
                             size_t value_len, size_t block_size);
    unsigned int select_primary_cluster_id() const;
    std::vector<unsigned int> get_placement_node_ids() const;
    std::string get_primary_proxy_location() const;

    void generate_placement(unsigned int stripe_id);
    std::unique_ptr<coro_rpc::coro_rpc_server> rpc_server_{nullptr};
    std::unordered_map<std::string, std::unique_ptr<coro_rpc::coro_rpc_client>> proxies_;
    ECSchema ec_schema_;
    std::unordered_map<unsigned int, Cluster> cluster_table_;
    std::unordered_map<unsigned int, Node> node_table_;
    std::unordered_map<unsigned int, Stripe> stripe_table_;
    std::unordered_map<std::string, ObjectInfo> commited_object_table_;
    std::unordered_map<std::string, ObjectInfo> updating_object_table_;

    std::mutex mutex_;
    unsigned int cur_stripe_id_;
    int num_of_clusters_;
    int num_of_nodes_per_cluster_;
    unsigned int primary_cluster_id_;
    std::string ip_;
    int port_;
    std::string xml_path_;
    unsigned int cur_block_id_;
  };
}
