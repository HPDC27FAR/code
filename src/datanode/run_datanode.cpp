#include "datanode.h"
#include <cstdlib>

using namespace ECProject;
int main(int argc, char **argv)
{
  if (argc != 3) {
    std::cerr << "Usage: run_datanode ip port" << std::endl;
    return 1;
  }
  std::string ip(argv[1]);
  int port = std::stoi(argv[2]);
  Datanode datanode(ip, port);
  datanode.run();
  return 0;
}
