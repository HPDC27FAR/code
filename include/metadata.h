#pragma once

#include "ec/utils.h"
#include "ec/erasure_code.h"
#include "ec/rs.h"
#include "ec/lrc.h"

#define SOCKET_PORT_OFFSET 500
#define COORDINATOR_PORT 12121
#define CLIENT_PORT 21212

enum DegradeReadPathMode
{
  FAR_PATH = 0,
  BASIC_L_PATH = 1,
  FAR_G_PATH = 2,
  BASIC_G_PATH = 3,
  FAR_PLUS_ONE_PATH = 4,
  FAR_PLUS_TWO_PATH = 5
};

namespace ECProject
{
  struct ECSchema
  {
    bool partial_decoding;
    bool partial_scheme;
    bool repair_priority;
    bool repair_method;
    ECTYPE ec_type;
    ErasureCode *ec = nullptr;
    PlacementRule placement_rule;
    size_t block_size;

    ~ECSchema()
    {
      if (ec!= nullptr) {
        delete ec;
      }
    }

    void set_ec(ErasureCode *new_ec) {
      if (ec != nullptr) {
        delete ec;
        ec = nullptr;
      }
      ec = new_ec;
    }
  };

  struct ObjectInfo
  {
    size_t value_len;
    std::vector<unsigned int> stripes;
  };

  struct Stripe
  {
    unsigned int stripe_id;
    ErasureCode *ec = nullptr;
    size_t block_size;

    std::vector<unsigned int> blocks2nodes;
    std::vector<unsigned int> block_ids;
    std::vector<std::string> objects;

    ~Stripe()
    {
      if (ec != nullptr) {
        delete ec;
        ec = nullptr;
      }
    }
  };

  struct Node
  {
    unsigned int node_id;
    std::string node_ip;
    int node_port;
    unsigned int map2cluster;
  };

  struct Cluster
  {
    unsigned int cluster_id;
    std::string proxy_ip;
    int proxy_port;
    std::vector<unsigned int> nodes;
    std::unordered_set<unsigned int> holding_stripe_ids;
  };

  struct ParametersInfo
  {
    bool partial_decoding;
    bool partial_scheme;
    bool repair_priority;
    bool repair_method;
    ECTYPE ec_type;
    PlacementRule placement_rule = FLAT;
    CodingParameters cp;
    size_t block_size;
    DegradeReadPathMode path_mode = FAR_PATH;
  };

  struct PlacementInfo
  {
    ECTYPE ec_type;
    DegradeReadPathMode path_mode = FAR_PATH;
    std::vector<int> known_stragglers;
    bool partial_get = false;
    size_t value_len;
    size_t block_size;
    int target_stripe_pos = -1;
    int target_block_idx_in_stripe = -1;
    size_t block_offset = 0;
    size_t request_len = 0;
    std::string key;
    std::string client_ip;
    int client_port;
    CodingParameters cp;
    std::vector<std::vector<int>> partition_plan;
    std::vector<unsigned int> stripe_ids;
    std::vector<int> offsets;
    std::vector<unsigned int> block_ids;
    std::vector<std::pair<std::string, int>> datanode_ip_port;
  };

  struct DeletePlan
  {
    std::vector<unsigned int> block_ids;
    std::vector<std::pair<std::string, int>> blocks_info;
  };

  struct SetResp
  {
    std::string proxy_ip;
    int proxy_port;
  };

  struct PartialGetResp
  {
    std::string value;
    bool degraded_read = false;
  };

  ECFAMILY check_ec_family(ECTYPE ec_type);
  ErasureCode* ec_factory(ECTYPE ec_type, CodingParameters cp);
  RSCode* rs_factory(ECTYPE ec_type, CodingParameters cp);
  LocallyRepairableCode* lrc_factory(ECTYPE ec_type, CodingParameters cp);
  ErasureCode* clone_ec(ECTYPE ec_type, ErasureCode* ec);
  void parse_args(ParametersInfo& paras, std::string config_file);
}
