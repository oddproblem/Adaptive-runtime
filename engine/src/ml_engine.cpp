// ml_engine.cpp - thin binding over the XGBoost C API (libxgboost.so).
#include "ml_engine.h"

#include <cstdint>
#include <fstream>
#include <stdexcept>

#include "nlohmann/json.hpp"

// Minimal declarations of the stable XGBoost C API (see xgboost/c_api.h).
extern "C" {
typedef void* DMatrixHandle;
typedef void* BoosterHandle;
typedef uint64_t bst_ulong;
const char* XGBGetLastError();
int XGBoosterCreate(const DMatrixHandle dmats[], bst_ulong len, BoosterHandle* out);
int XGBoosterLoadModel(BoosterHandle handle, const char* fname);
int XGBoosterFree(BoosterHandle handle);
int XGDMatrixCreateFromMat(const float* data, bst_ulong nrow, bst_ulong ncol,
                           float missing, DMatrixHandle* out);
int XGDMatrixFree(DMatrixHandle handle);
int XGBoosterPredict(BoosterHandle handle, DMatrixHandle dmat, int option_mask,
                     unsigned ntree_limit, int training, bst_ulong* out_len,
                     const float** out_result);
}

namespace are {

static void check(int rc, const char* what) {
    if (rc != 0) throw std::runtime_error(std::string(what) + ": " + XGBGetLastError());
}

LinkWeightModel::LinkWeightModel(const std::string& model_json, const std::string& scaler_json) {
    std::ifstream f(scaler_json);
    if (!f) throw std::runtime_error("cannot open " + scaler_json);
    auto j = nlohmann::json::parse(f);
    mean_ = j.at("mean").get<std::vector<double>>();
    scale_ = j.at("scale").get<std::vector<double>>();
    if (mean_.size() != 3 || scale_.size() != 3)
        throw std::runtime_error("scaler must have 3 features");
    BoosterHandle b = nullptr;
    check(XGBoosterCreate(nullptr, 0, &b), "XGBoosterCreate");
    booster_ = b;
    check(XGBoosterLoadModel(b, model_json.c_str()), "XGBoosterLoadModel");
}

LinkWeightModel::~LinkWeightModel() {
    if (booster_) XGBoosterFree(booster_);
}

std::vector<double> LinkWeightModel::predict(const std::vector<std::vector<double>>& rows) {
    if (rows.empty()) return {};
    std::vector<float> buf;
    buf.reserve(rows.size() * 3);
    for (auto& r : rows)
        for (int k = 0; k < 3; ++k)   // z-score with the training scaler (spec 3b)
            buf.push_back(static_cast<float>((r[k] - mean_[k]) / scale_[k]));
    DMatrixHandle dm = nullptr;
    check(XGDMatrixCreateFromMat(buf.data(), rows.size(), 3, -1e30f, &dm), "XGDMatrixCreateFromMat");
    bst_ulong n = 0;
    const float* out = nullptr;
    int rc = XGBoosterPredict(booster_, dm, 0, 0, 0, &n, &out);
    std::vector<double> res;
    if (rc == 0) res.assign(out, out + n);
    XGDMatrixFree(dm);
    check(rc, "XGBoosterPredict");
    for (auto& v : res) v = std::max(0.0, v);
    return res;
}

double LinkWeightModel::predict(double delay_ms, double loss, double inv_bw) {
    return predict(std::vector<std::vector<double>>{{delay_ms, loss, inv_bw}})[0];
}

}  // namespace are
