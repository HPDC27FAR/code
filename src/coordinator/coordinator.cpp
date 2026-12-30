#include "coordinator.h"

namespace ECProject
{
  Coordinator::Coordinator(std::string ip, int port, std::string xml_path)
      : ip_(ip), port_(port), xml_path_(xml_path)
  {
    easylog::set_min_severity(easylog::Severity::ERROR);
    rpc_server_ = std::make_unique<coro_rpc::coro_rpc_server>(4, port_, ip_);
    rpc_server_->register_handler<&Coordinator::checkalive>(this);
    rpc_server_->register_handler<&Coordinator::set_erasure_coding_parameters>(this);
    rpc_server_->register_handler<&Coordinator::request_set>(this);
    rpc_server_->register_handler<&Coordinator::commit_object>(this);
    rpc_server_->register_handler<&Coordinator::request_get_partial>(this);
    rpc_server_->register_handler<&Coordinator::request_delete_by_stripe>(this);
    rpc_server_->register_handler<&Coordinator::list_stripes>(this);

    cur_stripe_id_ = 0;
    cur_block_id_ = 0;

    init_cluster_info();
    init_proxy_info();
  }
  Coordinator::~Coordinator() { rpc_server_->stop(); }

  void Coordinator::run() { auto err = rpc_server_->start(); }

  std::string Coordinator::checkalive(std::string msg)
  {
    return msg + " Hello, it's me. The coordinator!";
  }

  void Coordinator::set_erasure_coding_parameters(ParametersInfo paras)
  {
    ec_schema_.partial_decoding = paras.partial_decoding;
    ec_schema_.partial_scheme = paras.partial_scheme;
    ec_schema_.repair_priority = paras.repair_priority;
    ec_schema_.repair_method = paras.repair_method;
    ec_schema_.ec_type = paras.ec_type;
    ec_schema_.placement_rule = paras.placement_rule;
    ec_schema_.block_size = paras.block_size;
    ec_schema_.set_ec(ec_factory(paras.ec_type, paras.cp));
    reset_metadata();
  }

  SetResp Coordinator::request_set(
              std::vector<std::pair<std::string, size_t>> objects)
  {
    int num_of_objects = (int)objects.size();
    my_assert(num_of_objects > 0);
    mutex_.lock();
    for (int i = 0; i < num_of_objects; i++) {
      std::string key = objects[i].first;
      if (commited_object_table_.contains(key)) {
        mutex_.unlock();
        my_assert(false);
      }
    }
    mutex_.unlock();

    size_t total_value_len = 0;
    std::vector<ObjectInfo> new_objects;
    for (int i = 0; i < num_of_objects; i++) {
      ObjectInfo new_object;
      new_object.value_len = objects[i].second;
      my_assert(new_object.value_len % ec_schema_.block_size == 0);
      total_value_len += new_object.value_len;
      new_objects.push_back(new_object);
    }

    my_assert(total_value_len % (ec_schema_.block_size * ec_schema_.ec->k) == 0);

    PlacementInfo placement;

    init_placement_info(placement, objects[0].first,
                        total_value_len, ec_schema_.block_size);

    int num_of_stripes = total_value_len / (ec_schema_.ec->k * ec_schema_.block_size);
    size_t left_value_len = total_value_len;
    int cumulative_len = 0, obj_idx = 0;
    for (int i = 0; i < num_of_stripes; i++) {
      left_value_len -= ec_schema_.ec->k * ec_schema_.block_size;
      Stripe& stripe = new_stripe(ec_schema_.block_size, ec_schema_.ec);
      while (cumulative_len < ec_schema_.ec->k * ec_schema_.block_size) {
        stripe.objects.push_back(objects[obj_idx].first);
        new_objects[obj_idx].stripes.push_back(stripe.stripe_id);
        cumulative_len += objects[obj_idx].second;
        obj_idx++;
      }

      generate_placement(stripe.stripe_id);

      if (placement.partition_plan.empty()) {
        placement.partition_plan = stripe.ec->partition_plan;
      }
      placement.stripe_ids.push_back(stripe.stripe_id);
      for (auto& node_id : stripe.blocks2nodes) {
        auto& node = node_table_[node_id];
        placement.datanode_ip_port.push_back(
            std::make_pair(node.node_ip, node.node_port));
      }
      for (auto& block_id : stripe.block_ids) {
        placement.block_ids.push_back(block_id);
      }
    }
    my_assert(left_value_len == 0);

    mutex_.lock();
    for (int i = 0; i < num_of_objects; i++) {
      updating_object_table_[objects[i].first] = new_objects[i];
    }
    mutex_.unlock();

    unsigned int primary_cluster_id = select_primary_cluster_id();
    std::string selected_proxy_ip = cluster_table_[primary_cluster_id].proxy_ip;
    int selected_proxy_port = cluster_table_[primary_cluster_id].proxy_port;

    async_simple::coro::syncAwait(
        proxies_[selected_proxy_ip + std::to_string(selected_proxy_port)]
            ->call<&Proxy::encode_and_store_object>(placement));

    SetResp response;
    response.proxy_ip = selected_proxy_ip;
    response.proxy_port = selected_proxy_port + SOCKET_PORT_OFFSET;

    return response;
  }

  void Coordinator::commit_object(std::vector<std::string> keys, bool commit)
  {
    int num = (int)keys.size();
    if (commit) {
      mutex_.lock();
      for (int i = 0; i < num; i++) {
        my_assert(commited_object_table_.contains(keys[i]) == false &&
                  updating_object_table_.contains(keys[i]) == true);
        commited_object_table_[keys[i]] = updating_object_table_[keys[i]];
        updating_object_table_.erase(keys[i]);
      }
      mutex_.unlock();
    } else {
      for (int i = 0; i < num; i++) {
        ObjectInfo& objects = updating_object_table_[keys[i]];
        for (auto stripe_id : objects.stripes) {
          for (auto it = cluster_table_.begin(); it != cluster_table_.end(); it++) {
            Cluster& cluster = it->second;
            cluster.holding_stripe_ids.erase(stripe_id);
          }
          stripe_table_.erase(stripe_id);
          cur_stripe_id_--;
        }
      }
      mutex_.lock();
      for (int i = 0; i < num; i++) {
        my_assert(commited_object_table_.contains(keys[i]) == false &&
                  updating_object_table_.contains(keys[i]) == true);
        updating_object_table_.erase(keys[i]);
      }
      mutex_.unlock();
    }
  }

  size_t Coordinator::request_get_partial(std::string key, int block_idx,
                                          size_t block_offset,
                                          size_t request_len,
                                          std::string client_ip,
                                          int client_port,
                                          DegradeReadPathMode path_mode,
                                          std::vector<int> known_stragglers)
  {
    mutex_.lock();
    if (commited_object_table_.contains(key) == false) {
      mutex_.unlock();
      my_assert(false);
    }
    ObjectInfo &object = commited_object_table_[key];
    mutex_.unlock();

    my_assert(object.stripes.size() == 1);
    unsigned int stripe_id = object.stripes[0];
    Stripe &stripe = stripe_table_[stripe_id];
    my_assert(block_idx >= 0 && block_idx < stripe.ec->k);
    my_assert(block_offset + request_len <= stripe.block_size);

    PlacementInfo placement;
    init_placement_info(placement, key, object.value_len, stripe.block_size);
    placement.partition_plan = stripe.ec->partition_plan;
    placement.partial_get = true;
    placement.target_stripe_pos = 0;
    placement.target_block_idx_in_stripe = block_idx;
    placement.block_offset = block_offset;
    placement.request_len = request_len;
    placement.client_ip = client_ip;
    placement.client_port = client_port;
    placement.path_mode = path_mode;
    placement.known_stragglers = std::move(known_stragglers);
    placement.stripe_ids.push_back(stripe_id);
    placement.offsets.push_back(0);

    for (auto& node_id : stripe.blocks2nodes) {
      auto& node = node_table_[node_id];
      placement.datanode_ip_port.push_back(
          std::make_pair(node.node_ip, node.node_port));
    }
    for (auto& block_id : stripe.block_ids) {
      placement.block_ids.push_back(block_id);
    }

    std::string location = get_primary_proxy_location();

    async_simple::coro::syncAwait(
        proxies_[location]->call<&Proxy::decode_and_get_partial_block>(
            placement));

    return request_len;
  }

  void Coordinator::request_delete_by_stripe(std::vector<unsigned int> stripe_ids)
  {
    std::unordered_set<std::string> objects_key;
    int num_of_stripes = (int)stripe_ids.size();

    DeletePlan delete_info;
    for (int i = 0; i < num_of_stripes; i++) {
      auto &stripe = stripe_table_[stripe_ids[i]];
      for (auto key : stripe.objects) {
        objects_key.insert(key);
      }
      int n = stripe.ec->k + stripe.ec->m;
      my_assert(n == (int)stripe.blocks2nodes.size());
      for (int j = 0; j < n; j++) {
        delete_info.block_ids.push_back(stripe.block_ids[j]);
        auto &node = node_table_[stripe.blocks2nodes[j]];
        delete_info.blocks_info.push_back({node.node_ip, node.node_port});
      }
    }

    std::string location = get_primary_proxy_location();
    async_simple::coro::syncAwait(
        proxies_[location]->call<&Proxy::delete_blocks>(delete_info));

    for (int i = 0; i < num_of_stripes; i++) {
      for (auto it = cluster_table_.begin(); it != cluster_table_.end(); it++) {
        Cluster& cluster = it->second;
        cluster.holding_stripe_ids.erase(stripe_ids[i]);
      }
      stripe_table_.erase(stripe_ids[i]);
    }
    mutex_.lock();
    for (auto key : objects_key) {
      commited_object_table_.erase(key);
    }
    mutex_.unlock();
  }

  std::vector<unsigned int> Coordinator::list_stripes()
  {
    std::vector<unsigned int> stripe_ids;
    for (auto it = stripe_table_.begin(); it != stripe_table_.end(); it++) {
      stripe_ids.push_back(it->first);
    }
    return stripe_ids;
  }
}
