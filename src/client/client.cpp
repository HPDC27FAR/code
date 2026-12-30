#include "client.h"
#include <unistd.h>

namespace ECProject
{
  Client::Client(std::string ip, int port, std::string coordinator_ip,
                 int coordinator_port)
    : ip_(ip), port_(port), coordinator_ip_(coordinator_ip),
      coordinator_port_(coordinator_port),
      acceptor_(io_context_,
        asio::ip::tcp::endpoint(asio::ip::address::from_string(ip.c_str()), port_))
  {
    easylog::set_min_severity(easylog::Severity::ERROR);
    ip_ = normalize_connect_ip(ip_);
    coordinator_ip_ = normalize_connect_ip(coordinator_ip_);
    rpc_coordinator_ = std::make_unique<coro_rpc::coro_rpc_client>();
    async_simple::coro::syncAwait(
        rpc_coordinator_->connect(coordinator_ip_, std::to_string(coordinator_port_)));
  }

  Client::~Client() { acceptor_.close(); }

  void Client::set_ec_parameters(ParametersInfo parameters)
  {
    async_simple::coro::syncAwait(
        rpc_coordinator_->call<&Coordinator::set_erasure_coding_parameters>(parameters));
  }

  double Client::set(std::string key, std::string value)
  {
    std::vector<std::pair<std::string, size_t>> objects;
    objects.push_back({key, value.size()});
    auto response =
        async_simple::coro::syncAwait(
            rpc_coordinator_->call<&Coordinator::request_set>(objects)).value();

    double encoding_time = 0;
    asio::ip::tcp::socket socket_(io_context_);
    asio::ip::tcp::endpoint endpoint(asio::ip::make_address(
                                         normalize_connect_ip(response.proxy_ip)),
                                     response.proxy_port);
    socket_.connect(endpoint);

    std::vector<unsigned char> key_size_buf = int_to_bytes((int)key.size());
    asio::write(socket_, asio::buffer(key_size_buf, key_size_buf.size()));
    std::vector<unsigned char> value_size_buf = int_to_bytes((int)value.size());
      asio::write(socket_, asio::buffer(value_size_buf, value_size_buf.size()));

    asio::write(socket_, asio::buffer(key, key.size()));
    asio::write(socket_, asio::buffer(value, value.size()));

    std::vector<unsigned char> finish_buf(sizeof(int));
    asio::read(socket_, asio::buffer(finish_buf,
                                     finish_buf.size()));
    int finish = bytes_to_int(finish_buf);

    std::vector<unsigned char> encoding_time_buf(sizeof(double));
    asio::read(socket_, asio::buffer(encoding_time_buf,
                                     encoding_time_buf.size()));
    encoding_time = bytes_to_double(encoding_time_buf);

    asio::error_code ignore_ec;
    socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
    socket_.close(ignore_ec);

    std::vector<std::string> keys;
    for (auto& pair : objects) {
      keys.push_back(pair.first);
    }
    async_simple::coro::syncAwait(
        rpc_coordinator_->call<&Coordinator::commit_object>(keys, (bool)finish));

    return encoding_time;
  }

  PartialGetResp Client::get_partial_block(std::string key, int block_idx,
                                           size_t block_offset, size_t request_len,
                                           DegradeReadPathMode path_mode,
                                           std::vector<int> known_stragglers)
  {
    size_t value_len =
        async_simple::coro::syncAwait(
            rpc_coordinator_->call<&Coordinator::request_get_partial>(
                key, block_idx, block_offset, request_len,
                ip_, port_, path_mode, known_stragglers)).value();

    PartialGetResp response;
    std::string key_buf(key.size(), 0);
    std::string value_buf(value_len, 0);

    asio::ip::tcp::socket socket_(io_context_);
    acceptor_.accept(socket_);

    std::vector<unsigned char> size_buf(sizeof(int));
    asio::read(socket_, asio::buffer(size_buf, size_buf.size()));
    int degraded_read = bytes_to_int(size_buf);
    asio::read(socket_, asio::buffer(size_buf, size_buf.size()));
    int key_size = bytes_to_int(size_buf);
    asio::read(socket_, asio::buffer(size_buf, size_buf.size()));
    int value_size = bytes_to_int(size_buf);
    if (value_size > 0) {
      size_t read_len_of_key =
          asio::read(socket_, asio::buffer(key_buf.data(), key_buf.size()));
      my_assert(read_len_of_key == key.size() && key_buf == key);

      size_t read_len_of_value =
          asio::read(socket_, asio::buffer(value_buf.data(), value_buf.size()));
      my_assert(read_len_of_value == value_len);

      asio::error_code ignore_ec;
      socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
      socket_.close(ignore_ec);
    } else {
      value_buf.clear();
      std::cerr << "[GET-PARTIAL] unavailable: " << key << std::endl;
    }
    response.degraded_read = (degraded_read != 0);

    response.value = std::move(value_buf);
    return response;
  }

  void Client::delete_all_stripes()
  {
    auto stripe_ids =
        async_simple::coro::syncAwait(
            rpc_coordinator_->call<&Coordinator::list_stripes>()).value();
    async_simple::coro::syncAwait(
        rpc_coordinator_->call<&Coordinator::request_delete_by_stripe>(stripe_ids));
  }
}
