// Inbound adapter: signal model files (fitted offline by apps/research, loaded at startup).
//
//   horizon_s 5
//   intercept 0.0012
//   clamp_ticks 2
//   w imb1 0.41
//   w ofi_1s 0.08
//   ...
#pragma once

#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "domain/pricing/signal.hpp"

namespace qa::config {

inline SignalModel load_signal_model(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open signal model " + path);
    SignalModel m;
    m.enabled = true;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ss(line);
        std::string key;
        if (!(ss >> key) || key[0] == '#') continue;
        if (key == "horizon_s") ss >> m.horizon_s;
        else if (key == "intercept") ss >> m.intercept;
        else if (key == "clamp_ticks") ss >> m.clamp_ticks;
        else if (key == "w") {
            std::string name;
            double v = 0;
            ss >> name >> v;
            bool found = false;
            for (int i = 0; i < kFeatureCount; ++i)
                if (name == kFeatureNames[i]) { m.weights[static_cast<std::size_t>(i)] = v; found = true; }
            if (!found) throw std::runtime_error("unknown feature '" + name + "' in " + path);
        }
    }
    return m;
}

inline void save_signal_model(const std::string& path, const SignalModel& m, const std::string& comment) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (!f) throw std::runtime_error("cannot write " + path);
    std::fprintf(f, "# %s\nhorizon_s %.3f\nintercept %.8f\nclamp_ticks %.3f\n", comment.c_str(), m.horizon_s, m.intercept, m.clamp_ticks);
    for (int i = 0; i < kFeatureCount; ++i) std::fprintf(f, "w %s %.8f\n", kFeatureNames[i], m.weights[static_cast<std::size_t>(i)]);
    std::fclose(f);
}

}  // namespace qa::config
