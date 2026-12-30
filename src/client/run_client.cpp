#include "client.h"
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cstdlib>
#include <sstream>
#include <iostream>
#include <limits>

using namespace ECProject;

int main(int argc, char **argv)
{
  if (argc != 2) {
    std::cerr << "Usage: run_client config_file" << std::endl;
    return 1;
  }
  const auto dir = std::filesystem::canonical("/proc/self/exe").parent_path().parent_path();
  ParametersInfo paras;
  parse_args(paras, (dir / argv[1]).string());
  my_assert(check_ec_family(paras.ec_type) == LRCs);

  const char *client_ip = std::getenv("ECPROJECT_CLIENT_IP");
  if (!client_ip || !*client_ip) client_ip = "127.0.0.1";
  Client client(client_ip, CLIENT_PORT, "127.0.0.1", COORDINATOR_PORT);
  client.set_ec_parameters(paras);
  const std::string key = "Obj00";
  client.set(key, generate_random_string(paras.block_size * paras.cp.k));

  size_t request_len = paras.block_size;
  size_t block_offset = 0;
  int failed_idx = 0;
  std::cout << "[DEGRADE-READ] Input target failed data block index "
            << "(0-" << (paras.cp.k - 1) << "): ";
  if (!(std::cin >> failed_idx)) return 1;
  my_assert(0 <= failed_idx && failed_idx < paras.cp.k);

  std::cout << "[DEGRADE-READ] Input block offset in bytes "
            << "(0-" << (paras.block_size - 1) << "): ";
  if (!(std::cin >> block_offset)) return 1;
  my_assert(block_offset < paras.block_size);

  std::cout << "[DEGRADE-READ] Input request length in bytes "
            << "(must satisfy offset + length <= block_size="
            << paras.block_size << "): ";
  if (!(std::cin >> request_len)) return 1;
  my_assert(request_len > 0);
  my_assert(request_len <= paras.block_size - block_offset);
  std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');

  std::cout << "FAR_STRIPE_READY" << std::endl;
  const int total_block_num = paras.cp.k + paras.cp.g + paras.cp.l;

  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream input(line);
    std::string method;
    int count = 0;
    input >> method >> count;
    const bool mixed = method == "mixed";
    my_assert(count > 0 && (mixed || method == "proxy" || method == "basic-l" || method == "basic-g"));
    int warmup = 0;
    std::vector<int> targets;
    if (mixed) {
      my_assert((input >> warmup) && warmup >= 0);
      targets.resize(warmup + count);
      for (auto &idx : targets) {
        my_assert((input >> idx) && 0 <= idx && idx < paras.cp.k);
      }
    }
    const auto mode = method == "basic-l" ? BASIC_L_PATH :
                      method == "basic-g" ? BASIC_G_PATH : FAR_PATH;
    std::vector<int> known_stragglers;
    for (int idx; input >> idx;) {
      my_assert(0 <= idx && idx < total_block_num && idx != failed_idx);
      known_stragglers.push_back(idx);
    }

    using Clock = std::chrono::steady_clock;
    using Ns = std::chrono::nanoseconds;
    Clock::time_point begin, end;
    std::vector<Ns> samples(mixed ? count : 0);
    for (int i = -warmup; i < count; ++i) {
      const int target = mixed ? targets[i + warmup] : failed_idx;
      const auto start = Clock::now();
      auto result = client.get_partial_block(
          key, target, block_offset, request_len, mode, known_stragglers);
      end = Clock::now();
      if (mixed) {
        my_assert(result.value.size() == request_len && result.degraded_read == (target == failed_idx));
        if (i == 0) begin = start;
        if (i >= 0) samples[i] = std::chrono::duration_cast<Ns>(end - start);
      } else {
        const double latency = std::chrono::duration<double, std::milli>(end - start).count();
        std::cout << "real latency = " << latency
                  << " ms, returned bytes = " << result.value.size() << std::endl;
      }
    }
    if (mixed) {
      std::ostringstream output;
      output << "FAR_MIXED_NS " << std::chrono::duration_cast<Ns>(end - begin).count();
      for (auto value : samples) output << ' ' << value.count();
      std::cout << output.str() << std::endl;
    }
  }

  client.delete_all_stripes();
}
