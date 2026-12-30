#include "proxy.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <thread>

namespace ECProject
{
  namespace
  {
    std::chrono::milliseconds datanode_rpc_timeout()
    {
      return std::chrono::milliseconds(1000);
    }

    double configured_number(const char *name, double fallback)
    {
      const char *value = std::getenv(name);
      if (value == nullptr || *value == '\0') return fallback;
      char *end = nullptr;
      double number = std::strtod(value, &end);
      return end != value && *end == '\0' && std::isfinite(number)
                 ? number : fallback;
    }

    std::string configured_value(const char *name, const char *fallback)
    {
      const char *value = std::getenv(name);
      std::string result = value == nullptr || *value == '\0' ? fallback : value;
      std::transform(result.begin(), result.end(), result.begin(),
                     [](unsigned char c) { return std::tolower(c); });
      return result;
    }

    double configured_bandwidth()
    {
      const double bandwidth = configured_number("MODEL_BANDWIDTH_MIBPS", 50.0);
      return bandwidth > 0 ? bandwidth : 50.0;
    }

    constexpr size_t helper_chunk = 32 * 1024;
    constexpr const char *path_names[] = {
        "far", "basic-l", "far-g", "basic-g", "far+1", "far+2"};

    DegradeReadPathMode configured_path_mode()
    {
      const auto mode = configured_value("DEGRADED_READ_PATH", "far");
      for (size_t i = 0; i < std::size(path_names); ++i) {
        if (mode == path_names[i]) return static_cast<DegradeReadPathMode>(i);
      }
      my_assert(false);
      return FAR_PATH;
    }

    struct PathLatencyModel
    {
      double bandwidth = configured_bandwidth();
      double ratio = 0.5;
      double delay_ms = 20.0;

      PathLatencyModel()
      {
        const auto level = configured_value("STRAGGLER_LEVEL", "medium");
        if (level == "none" || level == "off" || level == "false") {
          ratio = 1.0;
          delay_ms = 0;
          return;
        } else if (level == "mild" || level == "light") {
          ratio = 0.8;
          delay_ms = 10.0;
        } else if (level == "heavy" || level == "severe") {
          ratio = 0.2;
          delay_ms = 50.0;
        }
        ratio = configured_number("STRAGGLER_BW_RATIO", ratio);
        delay_ms = configured_number("STRAGGLER_EXTRA_DELAY_MS", delay_ms);
        if (ratio <= 0) ratio = 1.0;
        if (delay_ms < 0) delay_ms = 0;
      }

      double predict(size_t helpers, size_t bytes, bool has_straggler) const
      {
        constexpr double d = 0.416568468482, a = 0.00831910655198;
        constexpr double b = 0.0959360441591, c = 1.00267798855;
        const double size_mib = static_cast<double>(bytes) / 1024 / 1024;
        const double block_ms = c * 1000 * size_mib / bandwidth;
        const double upload_ms = a + (has_straggler ? block_ms / ratio + delay_ms : block_ms);
        const double aggregation_ms = helpers * (a + block_ms);
        return d + b * size_mib + std::max(upload_ms, aggregation_ms);
      }
    };

    bool contains(const std::vector<int> &indices, int idx)
    {
      return std::find(indices.begin(), indices.end(), idx) != indices.end();
    }

    struct PartialReadPlan
    {
      std::vector<int> local, global;
      int configured_i = -1, effective_i = -1;
      int local_slow = -1;
      bool local_first = true;
      double local_ms = -1, global_ms = -1, timeout_ms = -1;
    };

    PartialReadPlan plan_partial_read(LocallyRepairableCode &lrc,
                                      const PlacementInfo &placement,
                                      DegradeReadPathMode mode)
    {
      PartialReadPlan plan;
      const int target = placement.target_block_idx_in_stripe;
      const bool adaptive = mode == FAR_PATH || mode == FAR_PLUS_ONE_PATH || mode == FAR_PLUS_TWO_PATH;
      const auto &known = placement.known_stragglers;
      const auto slow = [&](int idx) { return contains(known, idx); };

      if (adaptive || mode == BASIC_L_PATH) {
        std::vector<int> parity;
        std::vector<std::vector<int>> groups;
        lrc.local_or_column = true;
        lrc.help_blocks_for_single_block_repair(target, parity, groups, true);
        for (const auto &group : groups) {
          for (int idx : group) {
            if (!contains(plan.local, idx)) plan.local.push_back(idx);
          }
        }
        int first = 0;
        const int gid = lrc.bid2gid(target);
        if (gid < 0 || gid >= lrc.l || int(plan.local.size()) != lrc.get_group_size(gid, first) ||
            !contains(plan.local, lrc.k + lrc.g + gid)) {
          plan.local.clear();
        }
        if (!adaptive) return plan;
        plan.local_slow = std::any_of(plan.local.begin(), plan.local.end(), slow);
        plan.configured_i = mode == FAR_PLUS_TWO_PATH ? 2 : (mode == FAR_PLUS_ONE_PATH ? 1 : 0);
      }

      const int limit = lrc.k + (adaptive ? plan.configured_i : 0);
      for (int idx = 0; idx < lrc.k + lrc.g && int(plan.global.size()) < limit; ++idx) {
        if (idx != target && (mode == BASIC_G_PATH || !slow(idx))) plan.global.push_back(idx);
      }
      plan.local_first = !plan.local.empty();
      if (int(plan.global.size()) < lrc.k) {
        plan.global.clear();
        return plan;
      }
      if (!adaptive) return plan;
      plan.effective_i = int(plan.global.size()) - lrc.k;
      if (!plan.local_first || (!plan.local_slow && !plan.effective_i)) return plan;

      const PathLatencyModel model;
      plan.local_ms = model.predict(plan.local.size(), placement.request_len, plan.local_slow);
      if (plan.local_slow) {
        plan.global_ms = model.predict(plan.global.size(), placement.request_len, false);
        plan.local_first = plan.local_ms <= plan.global_ms;
      }
      if (plan.local_first && plan.effective_i > 0) {
        constexpr double default_factor = 1.10;
        const double factor = configured_number("LOCAL_TIMEOUT_FACTOR", default_factor);
        plan.timeout_ms = (factor > 0 ? factor : default_factor) * plan.local_ms;
      }
      return plan;
    }

    bool decode_target_from_global_helpers(
        LocallyRepairableCode *lrc, char **data, char **coding,
        int block_size, int target_idx, const std::vector<int> &helper_idxs)
    {
      my_assert((int)helper_idxs.size() == lrc->k);

      std::vector<int> coding_matrix(lrc->m * lrc->k, 0);
      lrc->make_encoding_matrix(coding_matrix.data());
      std::vector<int> selected_matrix(lrc->k * lrc->k, 0);
      std::vector<char *> selected_blocks(lrc->k);
      for (int row = 0; row < lrc->k; row++) {
        int block_idx = helper_idxs[row];
        if (block_idx < lrc->k) {
          selected_matrix[row * lrc->k + block_idx] = 1;
          selected_blocks[row] = data[block_idx];
        } else {
          my_assert(block_idx < lrc->k + lrc->g);
          int coding_idx = block_idx - lrc->k;
          std::copy_n(&coding_matrix[coding_idx * lrc->k], lrc->k,
                      &selected_matrix[row * lrc->k]);
          selected_blocks[row] = coding[coding_idx];
        }
      }

      std::vector<int> inverse_matrix(lrc->k * lrc->k, 0);
      int ret = jerasure_invert_matrix(
          selected_matrix.data(), inverse_matrix.data(), lrc->k, lrc->w);
      if (ret != 0) return false;

      char *target[] = {data[target_idx]};
      jerasure_matrix_encode(
          lrc->k, 1, lrc->w,
          &inverse_matrix[target_idx * lrc->k], selected_blocks.data(),
          target, block_size);
      return true;
    }
  }

  Proxy::Proxy(std::string ip, int port, std::string config_path)
        : ip_(ip), port_(port), config_path_(config_path),
        port_for_transfer_data_(port + SOCKET_PORT_OFFSET),
        acceptor_(io_context_, asio::ip::tcp::endpoint(asio::ip::address::from_string(ip.c_str()), port + SOCKET_PORT_OFFSET)),
        helper_bandwidth_mibps_(configured_bandwidth())
  {
    easylog::set_min_severity(easylog::Severity::ERROR);

    rpc_server_ = std::make_unique<coro_rpc::coro_rpc_server>(1, port_, ip_);
    rpc_server_->register_handler<&Proxy::checkalive>(this);
    rpc_server_->register_handler<&Proxy::encode_and_store_object>(this);
    rpc_server_->register_handler<&Proxy::decode_and_get_partial_block>(this);
    rpc_server_->register_handler<&Proxy::delete_blocks>(this);

    init_datanodes();
  }

  Proxy::~Proxy() {
    acceptor_.close();
    rpc_server_->stop();
  }

  void Proxy::run() { auto err = rpc_server_->start(); }

  std::string Proxy::checkalive(std::string msg)
  {
    return msg;
  }

  void Proxy::init_datanodes()
  {
    tinyxml2::XMLDocument xml;
    xml.LoadFile(config_path_.c_str());
    tinyxml2::XMLElement *root = xml.RootElement();
    my_assert(root != nullptr);
    for (tinyxml2::XMLElement *cluster = root->FirstChildElement();
      cluster != nullptr; cluster = cluster->NextSiblingElement()) {
      std::string cluster_id(cluster->Attribute("id"));
      std::string proxy(cluster->Attribute("proxy"));
      if (proxy == ip_ + ":" + std::to_string(port_)) {
        self_cluster_id_ = std::stoi(cluster_id);
      }
      for (tinyxml2::XMLElement *node = cluster->FirstChildElement()->FirstChildElement();
          node != nullptr; node = node->NextSiblingElement()) {
        std::string node_uri(node->Attribute("uri"));
        datanodes_[node_uri] = std::make_unique<coro_rpc::coro_rpc_client>();
        std::string ip = node_uri.substr(0, node_uri.find(':'));
        int port = std::stoi(node_uri.substr(node_uri.find(':') + 1, node_uri.size()));
        async_simple::coro::syncAwait(
            datanodes_[node_uri]->connect(normalize_connect_ip(ip),
                                          std::to_string(port)));
      }
    }
    my_assert(self_cluster_id_ >= 0);
  }

  void Proxy::write_to_datanode(const char *key, size_t key_len,
                                const char *value, size_t value_len,
                                const char *ip, int port)
  {
    try
    {
      std::string node_ip_port = std::string(ip) + ":" + std::to_string(port);
      async_simple::coro::syncAwait(
          datanodes_[node_ip_port]->call<&Datanode::handle_set>(
              ip_, port_for_transfer_data_, false));

      asio::error_code error;
      asio::ip::tcp::socket socket_(io_context_);
      asio::ip::tcp::resolver resolver(io_context_);
      asio::error_code con_error;
      asio::connect(socket_, resolver.resolve({normalize_connect_ip(std::string(ip)),
          std::to_string(port + 500)}), con_error);

      std::vector<unsigned char> key_size_buf = int_to_bytes(key_len);
      asio::write(socket_, asio::buffer(key_size_buf, key_size_buf.size()));

      std::vector<unsigned char> value_size_buf = int_to_bytes(value_len);
      asio::write(socket_, asio::buffer(value_size_buf, value_size_buf.size()));

      asio::write(socket_, asio::buffer(key, key_len));
      asio::write(socket_, asio::buffer(value, value_len));

      std::vector<unsigned char> finish_buf(sizeof(int));
      asio::read(socket_, asio::buffer(finish_buf, finish_buf.size()));
      int finish = bytes_to_int(finish_buf);

      asio::error_code ignore_ec;
      socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
      socket_.close(ignore_ec);

      if (!finish) {
        std::cout << "[Proxy" << self_cluster_id_ << "][SET]"
                  << " Set errors in datanodes!" << std::endl;
      }
    }
    catch (const std::exception &e)
    {
      std::cerr << e.what() << '\n';
    }
  }

  size_t Proxy::read_helper_payload(asio::ip::tcp::socket &socket, char *data,
                                    size_t bytes, asio::error_code &error)
  {
    size_t offset = 0;
    while (offset < bytes) {
      const size_t count = std::min(helper_chunk, bytes - offset);
      const auto duration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<double>(count / (helper_bandwidth_mibps_ * 1024 * 1024)));
      std::chrono::steady_clock::time_point ready;
      {
        std::lock_guard<std::mutex> lock(helper_bandwidth_mutex_);
        helper_bandwidth_ready_ = std::max(helper_bandwidth_ready_, std::chrono::steady_clock::now()) + duration;
        ready = helper_bandwidth_ready_;
      }
      std::this_thread::sleep_until(ready);
      offset += asio::read(socket, asio::buffer(data + offset, count), error);
      if (error) break;
    }
    return offset;
  }

  bool Proxy::read_from_datanode_range(const PlacementInfo &placement, int idx,
                                       char *value)
  {
    const int pos = placement.target_stripe_pos * (placement.cp.k + placement.cp.m) + idx;
    const auto &[ip, port] = placement.datanode_ip_port[pos];
    const size_t len = placement.request_len;
    const std::string block_id = std::to_string(placement.block_ids[pos]);
    const std::string node_uri = ip + ":" + std::to_string(port);

    try {
      const auto rpc = async_simple::coro::syncAwait(
          datanodes_.at(node_uri)->call_for<&Datanode::handle_get_range>(
              datanode_rpc_timeout(), block_id, block_id.size(),
              placement.block_offset, len));
      if (!rpc.has_value()) return false;

      asio::ip::tcp::socket socket(io_context_);
      asio::ip::tcp::resolver resolver(io_context_);
      asio::error_code ec;
      asio::connect(socket, resolver.resolve({normalize_connect_ip(ip),
          std::to_string(port + SOCKET_PORT_OFFSET)}), ec);
      if (ec) return false;

      std::vector<unsigned char> header(sizeof(int));
      asio::read(socket, asio::buffer(header));
      if (bytes_to_int(header) != int(block_id.size())) return false;
      asio::read(socket, asio::buffer(header));
      if (bytes_to_int(header) != int(len)) return false;
      std::string key(block_id.size(), 0);
      asio::read(socket, asio::buffer(key));
      if (key != block_id) return false;

      const size_t payload_bytes = idx == placement.target_block_idx_in_stripe
          ? asio::read(socket, asio::buffer(value, len), ec)
          : read_helper_payload(socket, value, len, ec);
      if (ec || payload_bytes != len) return false;
      const auto finish = int_to_bytes(1);
      asio::write(socket, asio::buffer(finish), ec);
      return true;
    } catch (const std::exception &) {
      return false;
    }
  }

  void Proxy::delete_in_datanode(std::string block_id, const char *ip, int port)
  {
    try
    {
      std::string node_ip_port = std::string(ip) + ":" + std::to_string(port);
      async_simple::coro::syncAwait(
          datanodes_[node_ip_port]->call<&Datanode::handle_delete>(block_id));
    }
    catch(const std::exception& e)
    {
      std::cerr << e.what() << '\n';
    }
  }

  void Proxy::encode_and_store_object(PlacementInfo placement)
  {
    auto encode_and_store = [this, placement]() mutable {
      asio::ip::tcp::socket socket_(io_context_);
      acceptor_.accept(socket_);

      int stripe_num = (int)placement.stripe_ids.size();

      size_t value_buf_size = placement.value_len;

      std::vector<char> key_buf((int)placement.key.size(), 0);
      std::vector<char> value_buf(value_buf_size, 0);

      std::vector<unsigned char> size_buf(sizeof(int));
      asio::read(socket_, asio::buffer(size_buf.data(), size_buf.size()));
      int key_size = bytes_to_int(size_buf);
      my_assert(key_size == (int)placement.key.size());

      asio::read(socket_, asio::buffer(size_buf.data(), size_buf.size()));
      int value_size = bytes_to_int(size_buf);
      my_assert(value_size == value_buf_size);

      size_t read_len_of_key = asio::read(socket_,
          asio::buffer(key_buf.data(), key_buf.size()));
      my_assert(read_len_of_key == key_buf.size());

      size_t read_len_of_value = asio::read(socket_,
          asio::buffer(value_buf.data(), value_buf_size));
      my_assert(read_len_of_value == value_buf_size);

      double encoding_time = 0;
      char *object_value = value_buf.data();
      for (auto i = 0; i < placement.stripe_ids.size(); i++) {
        std::unique_ptr<ErasureCode> ec(ec_factory(placement.ec_type, placement.cp));
        std::vector<char *> data_v(ec->k);
        std::vector<char *> coding_v(ec->m);
        char **data = (char **)data_v.data();
        char **coding = (char **)coding_v.data();

        size_t cur_block_size = placement.block_size;
        my_assert(cur_block_size > 0);

        std::vector<std::vector<char>>
            space_for_parity_blocks(ec->m, std::vector<char>(cur_block_size));
        for (int j = 0; j < ec->k; j++) {
          data[j] = &object_value[j * cur_block_size];
        }
        for (int j = 0; j < ec->m; j++) {
          coding[j] = space_for_parity_blocks[j].data();
        }

        struct timeval start_time, end_time;
        gettimeofday(&start_time, NULL);
        ec->encode(data, coding, cur_block_size);
        gettimeofday(&end_time, NULL);
        encoding_time += end_time.tv_sec - start_time.tv_sec +
            (end_time.tv_usec - start_time.tv_usec) * 1.0 / 1000000;

        int num_of_datanodes_involved = ec->k + ec->m;
        int num_of_blocks_each_stripe = num_of_datanodes_involved;

        std::vector<std::thread> writers;
        int k = ec->k;
        for (int j = 0; j < num_of_datanodes_involved; j++) {
          std::string block_id = std::to_string(
              placement.block_ids[i * num_of_blocks_each_stripe + j]);
          std::pair<std::string, int> ip_and_port_of_datanode =
              placement.datanode_ip_port[i * num_of_blocks_each_stripe + j];
          writers.push_back(
            std::thread([this, j, k, block_id, data, coding, cur_block_size,
                ip_and_port_of_datanode]() {
              if (j < k) {
                write_to_datanode(block_id.c_str(), block_id.size(),
                                  data[j], cur_block_size,
                                  ip_and_port_of_datanode.first.c_str(),
                                  ip_and_port_of_datanode.second);
                } else {
                write_to_datanode(block_id.c_str(), block_id.size(),
                                  coding[j - k], cur_block_size,
                                  ip_and_port_of_datanode.first.c_str(),
                                  ip_and_port_of_datanode.second);
                }
          }));
        }
        for (auto j = 0; j < writers.size(); j++) {
          writers[j].join();
        }

        object_value += (ec->k * cur_block_size);
      }

      std::vector<unsigned char> finish = int_to_bytes(1);
      asio::write(socket_, asio::buffer(finish, finish.size()));

      std::vector<unsigned char> encoding_time_buf = double_to_bytes(encoding_time);
      asio::write(socket_, asio::buffer(encoding_time_buf, encoding_time_buf.size()));

      asio::error_code ignore_ec;
      socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
      socket_.close(ignore_ec);
    };
    try
    {
      std::thread new_thread(encode_and_store);
      new_thread.detach();
    }
    catch(const std::exception& e)
    {
      std::cerr << e.what() << '\n';
    }
  }

  void Proxy::decode_and_get_partial_block(PlacementInfo placement)
  {
    auto decode_and_transfer = [this, placement = std::move(placement)]() mutable {
      using Clock = std::chrono::steady_clock;

      std::shared_lock read_guard(partial_reads_);
      const int target = placement.target_block_idx_in_stripe;
      const int n = placement.cp.k + placement.cp.m;
      const size_t len = placement.request_len;
      my_assert(placement.partial_get && placement.target_stripe_pos >= 0);
      my_assert(target >= 0 && target < placement.cp.k && len > 0);

      std::string result(len, 0);
      const bool degraded = !read_from_datanode_range(placement, target, result.data());

      auto send_result = [&] {
        asio::ip::tcp::socket socket(io_context_);
        socket.connect({asio::ip::make_address(normalize_connect_ip(placement.client_ip)),
                        static_cast<unsigned short>(placement.client_port)});
        for (int field : {int(degraded), result.empty() ? 0 : int(placement.key.size()), int(result.size())}) {
          const auto header = int_to_bytes(field);
          asio::write(socket, asio::buffer(header));
        }
        if (!result.empty()) {
          asio::write(socket, asio::buffer(placement.key));
          asio::write(socket, asio::buffer(result));
        }
        asio::error_code ec;
        socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
      };

      if (!degraded) {
        send_result();
      } else {
        std::unique_ptr<ErasureCode> code(ec_factory(placement.ec_type, placement.cp));
        auto *lrc = dynamic_cast<LocallyRepairableCode *>(code.get());
        my_assert(lrc != nullptr);
        lrc->init_coding_parameters(placement.cp);
        lrc->partition_plan = placement.partition_plan;
        if (lrc->partition_plan.empty()) lrc->build_single_cluster_layout();
        const auto mode = placement.path_mode == FAR_PATH ? configured_path_mode() : placement.path_mode;
        const auto plan = plan_partial_read(*lrc, placement, mode);

        std::vector<std::unique_ptr<char[]>> buffers(n);
        std::vector<char *> blocks(n);
        blocks[target] = result.data();
        std::mutex mutex;
        std::condition_variable cv;
        std::vector<int> first_k;
        size_t local_ok = 0, finished = 0;
        bool global_active = !plan.local_first;
        auto local_ready = [&] {
          return plan.local_first && !plan.local.empty() && local_ok == plan.local.size();
        };
        auto ready = [&] {
          return local_ready() || (global_active && int(first_k.size()) == lrc->k);
        };

        std::vector<std::jthread> readers;
        readers.reserve(n);
        auto launch = [&](const std::vector<int> &helpers) {
          for (int idx : helpers) {
            if (blocks[idx]) continue;
            buffers[idx] = std::make_unique_for_overwrite<char[]>(len);
            blocks[idx] = buffers[idx].get();
            readers.emplace_back([&, idx] {
              const bool ok = read_from_datanode_range(placement, idx, blocks[idx]);
              {
                std::lock_guard lock(mutex);
                ++finished;
                if (ok && !ready()) {
                  if (contains(plan.local, idx)) ++local_ok;
                  if (int(first_k.size()) < lrc->k && contains(plan.global, idx)) {
                    first_k.push_back(idx);
                  }
                }
              }
              cv.notify_one();
            });
          }
        };

        const auto start = Clock::now();
        launch(plan.local_first ? plan.local : plan.global);
        std::unique_lock lock(mutex);
        if (plan.timeout_ms > 0) {
          const auto deadline = start + std::chrono::duration<double, std::milli>(plan.timeout_ms);
          if (!cv.wait_until(lock, deadline, ready)) {
            global_active = true;
            if (!ready()) {
              lock.unlock();
              launch(plan.global);
              lock.lock();
            }
          }
        }
        cv.wait(lock, [&] { return ready() || finished == readers.size(); });
        const bool use_local = local_ready();
        const bool use_global = !use_local && ready();
        lock.unlock();

        char **data = blocks.data();
        char **coding = data + lrc->k;
        int erasures[] = {target, -1};
        const bool recovered = use_local
            ? lrc->decode_local(data, coding, len, erasures, 1, lrc->bid2gid(target))
            : use_global && decode_target_from_global_helpers(
                  lrc, data, coding, len, target, first_k);
        if (!recovered) result.clear();
        send_result();

        readers.clear();
      }
    };
    std::thread(std::move(decode_and_transfer)).detach();
  }

  void Proxy::delete_blocks(DeletePlan delete_info)
  {
    auto delete_blocks_in_stripe = [this, delete_info]() {
      std::unique_lock delete_guard(partial_reads_);
      my_assert(delete_info.block_ids.size() ==
          delete_info.blocks_info.size());
      int num_of_blocks_to_delete = delete_info.block_ids.size();
      std::vector<std::thread> deleters;
      for (int i = 0; i < num_of_blocks_to_delete; i++) {
        std::pair<std::string, int> ip_and_port_of_datanode =
            delete_info.blocks_info[i];
        std::string block_id = std::to_string(delete_info.block_ids[i]);
        deleters.push_back(
          std::thread([this, block_id, ip_and_port_of_datanode](){
              delete_in_datanode(block_id, ip_and_port_of_datanode.first.c_str(),
              ip_and_port_of_datanode.second);
        }));
      }
      for (int i = 0; i < num_of_blocks_to_delete; i++) {
        deleters[i].join();
      }
    };
    try
    {
      std::thread new_thread(delete_blocks_in_stripe);
      new_thread.join();
    }
    catch(const std::exception& e)
    {
      std::cerr << e.what() << '\n';
    }
  }
}
