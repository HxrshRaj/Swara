// cli.h - minimal "--key value" / "--flag" parser shared by the net tools.
#pragma once

#include <map>
#include <stdexcept>
#include <string>

namespace swara::net {

class Cli {
public:
    Cli(int argc, char** argv)
    {
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a.rfind("--", 0) != 0) {
                positional_ += (positional_.empty() ? "" : " ") + a;
                continue;
            }
            std::string v = "true";
            if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0)
                v = argv[++i];
            m_[a.substr(2)] = v;
        }
    }
    bool has(const std::string& k) const { return m_.count(k) > 0; }
    std::string str(const std::string& k, const std::string& d = "") const
    {
        auto it = m_.find(k);
        return it == m_.end() ? d : it->second;
    }
    double num(const std::string& k, double d) const
    {
        auto it = m_.find(k);
        return it == m_.end() ? d : std::stod(it->second);
    }
    const std::string& positional() const { return positional_; }

private:
    std::map<std::string, std::string> m_;
    std::string positional_;
};

} // namespace swara::net
