#include "coordinator.h"

namespace ECProject
{
  void Coordinator::init_ec_schema(std::string config_file)
  {
    ParametersInfo paras;
    parse_args(paras, config_file);
    set_erasure_coding_parameters(paras);
  }

  void Coordinator::init_cluster_info()
  {
    tinyxml2::XMLDocument xml;
    xml.LoadFile(xml_path_.c_str());
    tinyxml2::XMLElement *root = xml.RootElement();
    my_assert(root != nullptr);
    unsigned int node_id = 0;
    num_of_clusters_ = 0;
    num_of_nodes_per_cluster_ = 0;
    primary_cluster_id_ = 0;
    bool seen_cluster = false;

    for (tinyxml2::XMLElement *cluster = root->FirstChildElement();
          cluster != nullptr; cluster = cluster->NextSiblingElement())
    {
      unsigned int cluster_id(std::stoi(cluster->Attribute("id")));
      std::string proxy(cluster->Attribute("proxy"));

      cluster_table_[cluster_id].cluster_id = cluster_id;
      auto pos = proxy.find(':');
      cluster_table_[cluster_id].proxy_ip = proxy.substr(0, pos);
      cluster_table_[cluster_id].proxy_port = std::stoi(proxy.substr(pos + 1, proxy.size()));

      int nodes_in_cluster = 0;
      for (tinyxml2::XMLElement *node = cluster->FirstChildElement()->FirstChildElement();
            node != nullptr; node = node->NextSiblingElement())
      {
        cluster_table_[cluster_id].nodes.push_back(node_id);

        std::string node_uri(node->Attribute("uri"));
        node_table_[node_id].node_id = node_id;
        auto pos = node_uri.find(':');
        node_table_[node_id].node_ip = node_uri.substr(0, pos);
        node_table_[node_id].node_port = std::stoi(node_uri.substr(pos + 1, node_uri.size()));
        node_table_[node_id].map2cluster = cluster_id;
        node_id++;
        nodes_in_cluster++;
      }
      num_of_nodes_per_cluster_ = std::max(num_of_nodes_per_cluster_, nodes_in_cluster);
      if (!seen_cluster || cluster_id < primary_cluster_id_) {
        primary_cluster_id_ = cluster_id;
        seen_cluster = true;
      }
      num_of_clusters_++;
    }
  }

  void Coordinator::init_proxy_info()
  {
    for (auto cur = cluster_table_.begin(); cur != cluster_table_.end(); cur++) {
      std::string proxy_ip = cur->second.proxy_ip;
      int proxy_port = cur->second.proxy_port;
      std::string location = proxy_ip + std::to_string(proxy_port);
      my_assert(proxies_.contains(location) == false);

      proxies_[location] = std::make_unique<coro_rpc::coro_rpc_client>();
      async_simple::coro::syncAwait(
          proxies_[location]->connect(normalize_connect_ip(proxy_ip),
                                      std::to_string(proxy_port)));
      auto msg = async_simple::coro::syncAwait(proxies_[location]->call<&Proxy::checkalive>("hello"));
      if (msg != "hello") {
        std::cout << "[Proxy Check] failed to connect " << location << std::endl;
      }
    }
  }

  void Coordinator::reset_metadata()
  {
    cur_stripe_id_ = 0;
    cur_block_id_ = 0;
    commited_object_table_.clear();
    updating_object_table_.clear();
    for (auto& kv : stripe_table_) {
      if (kv.second.ec != nullptr) {
        delete kv.second.ec;
        kv.second.ec = nullptr;
      }
    }
    stripe_table_.clear();
    for (auto &kv : cluster_table_) {
      kv.second.holding_stripe_ids.clear();
    }
  }

  Stripe& Coordinator::new_stripe(size_t block_size, ErasureCode *ec)
  {
    my_assert(ec != nullptr);
    Stripe temp;
    temp.stripe_id = cur_stripe_id_++;
    temp.block_size = block_size;
    stripe_table_[temp.stripe_id] = temp;
    stripe_table_[temp.stripe_id].ec = clone_ec(ec_schema_.ec_type, ec);
    return stripe_table_[temp.stripe_id];
  }

  void Coordinator::init_placement_info(PlacementInfo &placement, std::string key,
                                        size_t value_len, size_t block_size)
  {
    placement.ec_type = ec_schema_.ec_type;
    placement.key = key;
    placement.value_len = value_len;
    ec_schema_.ec->get_coding_parameters(placement.cp);
    placement.block_size = block_size;
  }

  unsigned int Coordinator::select_primary_cluster_id() const
  {
    my_assert(cluster_table_.contains(primary_cluster_id_));
    return primary_cluster_id_;
  }

  std::vector<unsigned int> Coordinator::get_placement_node_ids() const
  {
    unsigned int cluster_id = select_primary_cluster_id();
    auto it = cluster_table_.find(cluster_id);
    my_assert(it != cluster_table_.end());
    return it->second.nodes;
  }

  std::string Coordinator::get_primary_proxy_location() const
  {
    unsigned int cluster_id = select_primary_cluster_id();
    auto it = cluster_table_.find(cluster_id);
    my_assert(it != cluster_table_.end());
    return it->second.proxy_ip + std::to_string(it->second.proxy_port);
  }

  void Coordinator::find_out_stripe_partitions(unsigned int stripe_id)
  {
    Stripe& stripe = stripe_table_[stripe_id];
    stripe.ec->partition_plan.clear();
    std::unordered_map<unsigned int, std::vector<int>> blocks_in_clusters;
    for (int i = 0; i < stripe.ec->k + stripe.ec->m; i++) {
      unsigned int node_id = stripe.blocks2nodes[i];
      unsigned int cluster_id = node_table_[node_id].map2cluster;
      if (blocks_in_clusters.find(cluster_id) == blocks_in_clusters.end()) {
        blocks_in_clusters[cluster_id] = std::vector<int>({i});
      } else {
        blocks_in_clusters[cluster_id].push_back(i);
      }
    }
    for (auto& kv : blocks_in_clusters) {
      stripe.ec->partition_plan.push_back(kv.second);
    }
  }
}
