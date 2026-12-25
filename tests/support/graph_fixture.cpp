#include "support/graph_fixture.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <queue>
#include <random>
#include <stdexcept>

namespace graphstore::test {

TempDir::TempDir() {
    static std::atomic<unsigned long long> counter{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::random_device device;
    for (int attempt = 0; attempt < 100; ++attempt) {
        auto candidate = std::filesystem::temp_directory_path() /
                         ("graphstore-test-" + std::to_string(stamp) + "-" +
                          std::to_string(device()) + "-" + std::to_string(counter++));
        if (std::filesystem::create_directory(candidate)) {
            path_ = candidate;
            return;
        }
    }
    throw std::runtime_error("TempDir: could not create a unique directory");
}

TempDir::~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
}

std::string dataPath(const std::string& fileName) {
    return (std::filesystem::path(GRAPHSTORE_TEST_DATA_DIR) / fileName).string();
}

void writeUsersFile(const std::filesystem::path& path,
                    const std::vector<std::string>& names,
                    const std::vector<Edge>& edges) {
    const Adjacency adjacency = adjacencyOf(names.size(), edges);
    std::ofstream out(path);
    if (!out) {
        throw std::runtime_error("writeUsersFile: cannot open " + path.string());
    }
    out << names.size() << '\n';
    for (std::size_t id = 0; id < names.size(); ++id) {
        out << id << ":\n";
        out << names[id] << '\n';
        out << 1990 << '\n';
        out << 10000 + id << '\n';
        for (std::size_t i = 0; i < adjacency[id].size(); ++i) {
            if (i != 0) {
                out << ' ';
            }
            out << adjacency[id][i];
        }
        out << '\n';
    }
}

std::unique_ptr<Network> loadNetwork(const std::string& path) {
    auto network = std::make_unique<Network>();
    network->readUsers(path.c_str());
    return network;
}

std::vector<Edge> randomGraph(std::uint32_t seed, std::size_t users, double edgeProbability) {
    std::mt19937 rng(seed);
    const double scaled = edgeProbability * 4294967296.0;
    const std::uint64_t threshold =
        scaled <= 0.0 ? 0 : (scaled >= 4294967296.0 ? 4294967296ULL
                                                     : static_cast<std::uint64_t>(scaled));
    std::vector<Edge> edges;
    for (std::size_t a = 0; a < users; ++a) {
        for (std::size_t b = a + 1; b < users; ++b) {
            if (static_cast<std::uint64_t>(rng()) < threshold) {
                edges.emplace_back(a, b);
            }
        }
    }
    return edges;
}

Adjacency adjacencyOf(std::size_t users, const std::vector<Edge>& edges) {
    Adjacency adjacency(users);
    for (const auto& [a, b] : edges) {
        adjacency[a].push_back(b);
        adjacency[b].push_back(a);
    }
    return adjacency;
}

std::optional<std::size_t> referenceBfsDistance(const Adjacency& adjacency,
                                                std::size_t from, std::size_t to) {
    std::vector<std::optional<std::size_t>> dist(adjacency.size());
    std::queue<std::size_t> frontier;
    dist[from] = 0;
    frontier.push(from);
    while (!frontier.empty()) {
        const std::size_t current = frontier.front();
        frontier.pop();
        if (current == to) {
            return dist[current];
        }
        for (std::size_t next : adjacency[current]) {
            if (!dist[next]) {
                dist[next] = *dist[current] + 1;
                frontier.push(next);
            }
        }
    }
    return std::nullopt;
}

}  // namespace graphstore::test
