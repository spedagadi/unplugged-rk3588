// Minimal reader/inference for the .plxgb XGBoost ensembles the Zion models
// ship as. Ported from libplacebo's src/ml_model.c (same on-disk layout), so a
// feature vector produces the same prediction on either side. Self-contained
// on purpose: the board's fused renderer does not link libplacebo.
#pragma once

#include <cstdint>
#include <vector>

struct MlpTree {
    struct Node {
        int32_t left = -1, right = -1, feature = -1;
        float threshold = 0.0f;
    };
    std::vector<Node> nodes;
    std::vector<float> weights;
};

struct MlpModel {
    uint32_t feature_count = 0;
    uint32_t tree_count = 0;
    float base_score = 0.0f;
    float learning_rate = 0.0f;
    std::vector<MlpTree> trees;
    char path[256] = {0};

    bool load(const char *path);
    // Returns false if the feature count does not match the model.
    bool predict(const float *features, int feature_count, float *out) const;
};