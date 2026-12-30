#include "datanode.h"
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>

namespace ECProject
{
  namespace
  {
    double read_setting(const char *name)
    {
      const char *value = std::getenv(name);
      if (!value) return 0;
      char *end = nullptr;
      const double number = std::strtod(value, &end);
      return *end == '\0' && std::isfinite(number) && number > 0 ? number : 0;
    }

    void delay_read()
    {
      static const double delay_ms = read_setting("ECPROJECT_READ_DELAY_MS");
      if (delay_ms > 0) {
        std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(delay_ms));
      }
    }
  }

  void Datanode::write_payload(asio::ip::tcp::socket &socket, const char *data, size_t bytes)
  {
    static const double bandwidth = read_setting("ECPROJECT_READ_BANDWIDTH_MIBPS");
    if (bandwidth <= 0) {
      asio::write(socket, asio::buffer(data, bytes));
      return;
    }

    for (size_t offset = 0; offset < bytes;) {
      const size_t count = std::min<size_t>(32 * 1024, bytes - offset);
      const auto duration = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<double>(count / (bandwidth * 1024 * 1024)));
      std::chrono::steady_clock::time_point ready;
      {
        std::lock_guard<std::mutex> lock(bandwidth_mutex_);
        bandwidth_ready_ = std::max(bandwidth_ready_, std::chrono::steady_clock::now()) + duration;
        ready = bandwidth_ready_;
      }
      std::this_thread::sleep_until(ready);
      asio::write(socket, asio::buffer(data + offset, count));
      offset += count;
    }
  }

  Datanode::Datanode(std::string ip, int port)
      : ip_(ip), port_(port),
        acceptor_(io_context_,
                  asio::ip::tcp::endpoint(asio::ip::address::from_string(ip.c_str()),
                  port + SOCKET_PORT_OFFSET))
  {
    easylog::set_min_severity(easylog::Severity::ERROR);

    rpc_server_ = std::make_unique<coro_rpc::coro_rpc_server>(1, port_, ip_);
    rpc_server_->register_handler<&Datanode::checkalive>(this);
    rpc_server_->register_handler<&Datanode::handle_set>(this);
    rpc_server_->register_handler<&Datanode::handle_get_range>(this);
    rpc_server_->register_handler<&Datanode::handle_delete>(this);

    port_for_transfer_data_ = port + SOCKET_PORT_OFFSET;

    std::filesystem::create_directories("./storage/" + std::to_string(port_));
  }

  Datanode::~Datanode()
  {
    acceptor_.close();
    rpc_server_->stop();
  }

  void Datanode::run()
  {
    auto err = rpc_server_->start();
  }

  bool Datanode::checkalive()
  {
    return true;
  }

  bool Datanode::store_data(std::string& key_buf, std::string& value_buf, size_t value_size)
  {
    std::string targetdir = "./storage/" + std::to_string(port_) + "/";
    std::string writepath = targetdir + key_buf;
    std::ofstream ofs(writepath, std::ios::binary | std::ios::out | std::ios::trunc);
    ofs.write(value_buf.data(), value_size);
    ofs.flush();
    ofs.close();
    if (!ofs) {
      std::cout << "[Datanode" << port_ << "][Disk] failed to set!\n";
      return false;
    }
    return true;
  }

  bool Datanode::access_data_range(std::string& key_buf, std::string& value_buf,
                                   size_t value_offset, size_t value_size)
  {
    std::string targetdir = "./storage/" + std::to_string(port_) + "/";
    std::string readpath = targetdir + key_buf;
    if (access(readpath.c_str(), 0) == -1) {
      std::cout << "[Datanode" << port_ << "][Disk][Get] file does not exist!"
                << readpath << std::endl;
      return false;
    } else {
      std::ifstream ifs(readpath, std::ios::binary);
      if (!ifs) {
        return false;
      }
      ifs.seekg(0, std::ios::end);
      std::streamoff file_size = ifs.tellg();
      if (file_size < 0 ||
          value_offset + value_size > static_cast<size_t>(file_size)) {
        return false;
      }
      ifs.seekg(value_offset, std::ios::beg);
      if (!ifs.good()) {
        return false;
      }
      ifs.read(value_buf.data(), value_size);
      if (static_cast<size_t>(ifs.gcount()) != value_size) {
        return false;
      }
      ifs.close();
    }
    return true;
  }

  void Datanode::handle_set(std::string src_ip, int src_port, bool ispull)
  {
    auto handler_push = [this]() mutable
    {
      try
      {
        asio::error_code ec;
        asio::ip::tcp::socket socket_(io_context_);
        acceptor_.accept(socket_);

        std::vector<unsigned char> size_buf(sizeof(int));
        asio::read(socket_, asio::buffer(size_buf, size_buf.size()), ec);
        int key_size = bytes_to_int(size_buf);
        asio::read(socket_, asio::buffer(size_buf, size_buf.size()), ec);
        int value_size = bytes_to_int(size_buf);

        if (value_size > 0) {
          std::string key_buf(key_size, 0);
          std::string value_buf(value_size, 0);
          asio::read(socket_, asio::buffer(key_buf.data(), key_buf.size()), ec);
          asio::read(socket_, asio::buffer(value_buf.data(), value_buf.size()), ec);

          bool ret = store_data(key_buf, value_buf, value_size);

          if (ret) {
            std::vector<unsigned char> finish = int_to_bytes(1);
            asio::write(socket_, asio::buffer(finish, finish.size()));
          } else {
            std::vector<unsigned char> finish = int_to_bytes(0);
            asio::write(socket_, asio::buffer(finish, finish.size()));
          }

          asio::error_code ignore_ec;
          socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
          socket_.close(ignore_ec);
        } else {
          std::cout << "[Datanode" << port_ << "][Write] no value received!" << std::endl;
        }
      }
      catch (const std::exception &e)
      {
        std::cerr << e.what() << '\n';
      }
    };
    auto handler_pull = [this, src_ip, src_port]() mutable
    {
      try
      {
        asio::ip::tcp::socket socket_(io_context_);
        asio::ip::tcp::resolver resolver(io_context_);
        asio::error_code con_error;
        asio::connect(socket_,
                      resolver.resolve({normalize_connect_ip(std::string(src_ip)),
                                        std::to_string(src_port)}),
                      con_error);
        asio::error_code ec;

        std::vector<unsigned char> size_buf(sizeof(int));
        asio::read(socket_, asio::buffer(size_buf, size_buf.size()), ec);
        int key_size = bytes_to_int(size_buf);
        asio::read(socket_, asio::buffer(size_buf, size_buf.size()), ec);
        int value_size = bytes_to_int(size_buf);

        if (value_size > 0) {
          std::string key_buf(key_size, 0);
          std::string value_buf(value_size, 0);
          asio::read(socket_, asio::buffer(key_buf.data(), key_buf.size()), ec);
          asio::read(socket_, asio::buffer(value_buf.data(), value_buf.size()), ec);

          bool ret = store_data(key_buf, value_buf, value_size);

          if (ret) {
            std::vector<unsigned char> finish = int_to_bytes(1);
            asio::write(socket_, asio::buffer(finish, finish.size()));
          } else {
            std::vector<unsigned char> finish = int_to_bytes(0);
            asio::write(socket_, asio::buffer(finish, finish.size()));
          }

          asio::error_code ignore_ec;
          socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
          socket_.close(ignore_ec);
        } else {
          std::cout << "[Datanode" << port_ << "][Write] no value received!" << std::endl;
        }
      }
      catch (const std::exception &e)
      {
        std::cerr << e.what() << '\n';
      }
    };
    try
    {
      if (ispull) {
        std::thread my_thread(handler_pull);
        my_thread.join();
      } else {
        std::thread my_thread(handler_push);
        my_thread.detach();
      }
    }
    catch (std::exception &e)
    {
      std::cout << "exception" << std::endl;
      std::cout << e.what() << std::endl;
    }
  }

  void Datanode::handle_get_range(std::string key, size_t key_len,
                                  size_t value_offset, size_t value_len)
  {
    auto handler = [this, key, key_len, value_offset, value_len]() mutable
    {
      asio::error_code ec;
      asio::ip::tcp::socket socket_(io_context_);
      acceptor_.accept(socket_);
      delay_read();

      std::vector<unsigned char> key_size_buf = int_to_bytes(key_len);
      asio::write(socket_, asio::buffer(key_size_buf, key_size_buf.size()));

      std::string value_buf(value_len, 0);
      bool ret = access_data_range(key, value_buf, value_offset, value_len);

      if (ret) {
        std::vector<unsigned char> value_size_buf = int_to_bytes(value_len);
        asio::write(socket_, asio::buffer(value_size_buf, value_size_buf.size()));

        asio::write(socket_, asio::buffer(key, key_len));
        write_payload(socket_, value_buf.data(), value_buf.length());

        std::vector<unsigned char> finish_buf(sizeof(int));
        asio::read(socket_, asio::buffer(finish_buf, finish_buf.size()));
      } else {
        std::vector<unsigned char> value_size_buf = int_to_bytes(0);
        asio::write(socket_, asio::buffer(value_size_buf, value_size_buf.size()));
      }

      asio::error_code ignore_ec;
      socket_.shutdown(asio::ip::tcp::socket::shutdown_both, ignore_ec);
      socket_.close(ignore_ec);
    };
    try
    {
      std::thread my_thread(handler);
      my_thread.detach();
    }
    catch (std::exception &e)
    {
      std::cout << "exception" << std::endl;
      std::cout << e.what() << std::endl;
    }
  }

  void Datanode::handle_delete(std::string block_key)
  {
      std::string file_path = "./storage/" + std::to_string(port_) + "/" + block_key;

      if (remove(file_path.c_str())) {
        std::cout << "[DEL] delete error!" << std::endl;
      }
  }
}
