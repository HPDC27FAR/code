#include "coordinator.h"
#include <filesystem>

using namespace ECProject;

int main(int argc, char **argv)
{
  if (argc > 2) {
    std::cerr << "Usage: run_coordinator [config_file]" << std::endl;
    return 1;
  }

  const auto project_dir =
      std::filesystem::canonical("/proc/self/exe").parent_path().parent_path();
  Coordinator coordinator("127.0.0.1", COORDINATOR_PORT,
                          (project_dir / "clusterinfo.xml").string());
  if (argc == 2) {
    coordinator.init_ec_schema((project_dir / argv[1]).string());
  }
  coordinator.run();
  return 0;
}
