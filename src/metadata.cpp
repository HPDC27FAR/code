#include "metadata.h"
#include <fstream>
#include <sstream>

namespace ECProject
{
  static const std::unordered_map<std::string, ECTYPE> ec_map = {
    {"RS", RS},
    {"AZURE_LRC", AZURE_LRC},
    {"AZURE_LRC_1", AZURE_LRC_1},
    {"OPTIMAL_LRC", OPTIMAL_LRC},
    {"OPTIMAL_CAUCHY_LRC", OPTIMAL_CAUCHY_LRC},
    {"UNIFORM_CAUCHY_LRC", UNIFORM_CAUCHY_LRC}
  };

  ECFAMILY check_ec_family(ECTYPE ec_type)
  {
    if (ec_type == AZURE_LRC || ec_type == AZURE_LRC_1 ||
        ec_type == OPTIMAL_LRC || ec_type == OPTIMAL_CAUCHY_LRC ||
        ec_type == UNIFORM_CAUCHY_LRC) {
      return LRCs;
    } else {
      return RSCodes;
    }
  }

  ErasureCode* ec_factory(ECTYPE ec_type, CodingParameters cp)
  {
    ErasureCode *ec;
    if (ec_type == RS) {
      ec = new RSCode(cp.k, cp.m);
    } else if (ec_type == AZURE_LRC) {
      ec = new Azu_LRC(cp.k, cp.l, cp.g);
    } else if (ec_type == AZURE_LRC_1) {
      ec = new Azu_LRC_1(cp.k, cp.l, cp.g);
    } else if (ec_type == OPTIMAL_LRC) {
      ec = new Opt_LRC(cp.k, cp.l, cp.g);
    } else if (ec_type == OPTIMAL_CAUCHY_LRC) {
      ec = new Opt_Cau_LRC(cp.k, cp.l, cp.g);
    } else if (ec_type == UNIFORM_CAUCHY_LRC) {
      ec = new Uni_Cau_LRC(cp.k, cp.l, cp.g);
    } else {
      ec = nullptr;
    }
    return ec;
  }

  RSCode* rs_factory(ECTYPE ec_type, CodingParameters cp)
  {
    RSCode *rs;
    if (ec_type == RS) {
      rs = new RSCode(cp.k, cp.m);
    } else {
      rs = nullptr;
    }
    return rs;
  }

  LocallyRepairableCode* lrc_factory(ECTYPE ec_type, CodingParameters cp)
  {
    LocallyRepairableCode *lrc;
    if (ec_type == AZURE_LRC) {
      lrc = new Azu_LRC(cp.k, cp.l, cp.g);
    } else if (ec_type == AZURE_LRC_1) {
      lrc = new Azu_LRC_1(cp.k, cp.l, cp.g);
    } else if (ec_type == OPTIMAL_LRC) {
      lrc = new Opt_LRC(cp.k, cp.l, cp.g);
    } else if (ec_type == OPTIMAL_CAUCHY_LRC) {
      lrc = new Opt_Cau_LRC(cp.k, cp.l, cp.g);
    } else if (ec_type == UNIFORM_CAUCHY_LRC) {
      lrc = new Uni_Cau_LRC(cp.k, cp.l, cp.g);
    } else {
      lrc = nullptr;
    }
    return lrc;
  }

  ErasureCode* clone_ec(ECTYPE ec_type, ErasureCode* ec)
  {
    CodingParameters cp;
    ec->get_coding_parameters(cp);
    return ec_factory(ec_type, cp);
  }

  void parse_args(ParametersInfo& paras, std::string config_file)
  {
    std::unordered_map<std::string, std::string> config;
    std::ifstream file(config_file);
    if (file.is_open()) {
      std::string line;
      while (std::getline(file, line)) {
        if (line.empty() || line[0] == '[' || line[0] == '#')
          continue;

        std::stringstream ss(line);
        std::string key, value;
        if (std::getline(ss, key, '=') && std::getline(ss, value)) {
          auto new_key_end = std::remove_if(key.begin(), key.end(),
                  [](unsigned char ch) { return std::isspace(ch); });
          key.erase(new_key_end, key.end());
          auto new_val_end = std::remove_if(value.begin(), value.end(),
              [](unsigned char ch) { return std::isspace(ch); });
          value.erase(new_val_end, value.end());
          config[key] = value;
        }
      }
      file.close();
    } else {
      std::cerr << "Unable to open " << config_file << std::endl;
      return;
    }

    paras.partial_decoding = (config["partial_decoding"] == "true");
    paras.partial_scheme = (config["partial_scheme"] == "true");
    paras.repair_priority = (config["repair_priority"] == "true");
    paras.repair_method = (config["repair_method"] == "true");
    std::string temp = config["ec_type"];
    if (ec_map.find(temp) == ec_map.end()) {
      std::cerr << "Unknown ec_type: " << temp << std::endl;
      exit(0);
    } else {
      paras.ec_type = ec_map.at(temp);
    }
    paras.block_size = std::stoul(config["block_size"]) * 1024;
    paras.cp.k = std::stoi(config["k"]);
    paras.cp.m = std::stoi(config["m"]);
    paras.cp.l = std::stoi(config["l"]);
    paras.cp.g = std::stoi(config["g"]);

    if (check_ec_family(paras.ec_type) == LRCs) {
      paras.cp.m = paras.cp.l + paras.cp.g;
    }
  }
}
