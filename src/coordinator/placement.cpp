#include "coordinator.h"

namespace ECProject
{
  void Coordinator::generate_placement(unsigned int stripe_id)
  {
    Stripe &stripe = stripe_table_[stripe_id];
    const int n = stripe.ec->k + stripe.ec->m;
    const auto available = get_placement_node_ids();
    my_assert(available.size() >= size_t(n));
    for (int i = 0; i < n; ++i) {
      stripe.block_ids.push_back(cur_block_id_++);
    }
    stripe.ec->build_single_cluster_layout();
    stripe.blocks2nodes.assign(available.begin(), available.begin() + n);
  }
}
