// ml_engine.h - XGBoost C API link-weight regressor (spec 3c). Regression only.
//
// Input  : z-normalised [delay_ms, loss_ratio, 1/bottleneck_bw_mbps]
// Output : W_link, a routing cost (0 = perfect link, 100 = unusable),
//          trained on the dataset target 100 - score. No class labels.
#pragma once

#include <string>
#include <vector>

namespace are {

class LinkWeightModel {
public:
    LinkWeightModel(const std::string& model_json, const std::string& scaler_json);
    ~LinkWeightModel();
    LinkWeightModel(const LinkWeightModel&) = delete;
    LinkWeightModel& operator=(const LinkWeightModel&) = delete;

    // Batch inference: rows of {delay_ms, loss, inv_bw}
    std::vector<double> predict(const std::vector<std::vector<double>>& rows);
    double predict(double delay_ms, double loss, double inv_bw);

private:
    void* booster_ = nullptr;
    std::vector<double> mean_, scale_;
};

}  // namespace are
