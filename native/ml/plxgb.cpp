#include "plxgb.h"

#include <cstdio>
#include <cstring>

#define MLP_MAGIC 0x47584c50u  // 'PLXG'
#define MLP_VERSION 1u

static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

bool MlpModel::load(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    snprintf(path, sizeof path, "%s", p);

    uint32_t magic = 0, version = 0, reserved = 0;
    if (!rd(f, &magic, 4) || !rd(f, &version, 4) ||
        !rd(f, &feature_count, 4) || !rd(f, &tree_count, 4) ||
        !rd(f, &reserved, 4) || !rd(f, &base_score, 4) ||
        !rd(f, &learning_rate, 4) || magic != MLP_MAGIC ||
        version != MLP_VERSION || feature_count == 0 || tree_count == 0) {
        fclose(f);
        return false;
    }

    trees.resize(tree_count);
    for (uint32_t t = 0; t < tree_count; t++) {
        uint32_t node_count = 0;
        if (!rd(f, &node_count, 4) || node_count == 0) { fclose(f); return false; }
        MlpTree &tree = trees[t];
        tree.nodes.resize(node_count);
        tree.weights.resize(node_count);
        for (uint32_t n = 0; n < node_count; n++) {
            MlpTree::Node &node = tree.nodes[n];
            uint8_t def_left = 0, split_type = 0;
            if (!rd(f, &node.left, 4) || !rd(f, &node.right, 4) ||
                !rd(f, &node.feature, 4) || !rd(f, &node.threshold, 4) ||
                !rd(f, &def_left, 1) || !rd(f, &split_type, 1)) {
                fclose(f);
                return false;
            }
        }
        if (!rd(f, tree.weights.data(), node_count * sizeof(float))) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

bool MlpModel::predict(const float *features, int count, float *out) const {
    if (!features || !out || count != (int)feature_count) return false;
    double result = base_score;
    for (const MlpTree &tree : trees) {
        int32_t node = 0;
        for (size_t steps = 0; steps < tree.nodes.size(); steps++) {
            const MlpTree::Node &cur = tree.nodes[node];
            if (cur.left < 0 || cur.right < 0) {
                // Leaf weights already carry the learning-rate contribution.
                result += tree.weights[node];
                break;
            }
            if (cur.feature < 0 || cur.feature >= count) return false;
            node = features[cur.feature] < cur.threshold ? cur.left : cur.right;
            if (node < 0 || node >= (int32_t)tree.nodes.size()) return false;
        }
    }
    *out = (float)result;
    return true;
}