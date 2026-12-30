#include "proxy.h"
#include <cstdlib>
#include <filesystem>

using namespace ECProject;
int main(int argc, char **argv)
{
  if (argc != 3) {
    std::cerr << "Usage: run_proxy ip port" << std::endl;
    return 1;
  }
  const std::string ip(argv[1]);
  const int port = std::stoi(argv[2]);

  const auto project_dir =
      std::filesystem::canonical("/proc/self/exe").parent_path().parent_path();
  Proxy proxy(ip, port, (project_dir / "clusterinfo.xml").string());
  proxy.run();
  return 0;
}
