#ifndef GRAPHSTORE_TESTS_SUPPORT_GRAPH_FIXTURE_H
#define GRAPHSTORE_TESTS_SUPPORT_GRAPH_FIXTURE_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "network.h"

namespace graphstore::test {

using Edge = std::pair<std::size_t, std::size_t>;
using Adjacency = std::vector<std::vector<std::size_t>>;

// Unique directory under the system temp path, removed with its contents on destruction.
class TempDir {
public:
    TempDir();
    ~TempDir();
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// Path of a file under tests/data.
std::string dataPath(const std::string& fileName);

// Writes a users file in the unindented legacy format: count line, then per user
// "<id>:", name, year, zip and a space-separated friend line. User i gets id i.
void writeUsersFile(const std::filesystem::path& path,
                    const std::vector<std::string>& names,
                    const std::vector<Edge>& edges);

// Heap-allocates a Network and calls readUsers(path) on it. Network is returned by
// pointer because it is shallow-copyable with a deleting destructor.
std::unique_ptr<Network> loadNetwork(const std::string& path);

// Undirected simple graph over ids 0..users-1; each unordered pair is an edge with
// probability edgeProbability, drawn from std::mt19937 seeded with seed.
std::vector<Edge> randomGraph(std::uint32_t seed, std::size_t users, double edgeProbability);

// Adjacency lists built from an undirected edge list.
Adjacency adjacencyOf(std::size_t users, const std::vector<Edge>& edges);

// BFS hop count from -> to computed without Network; nullopt when unreachable.
std::optional<std::size_t> referenceBfsDistance(const Adjacency& adjacency,
                                                std::size_t from, std::size_t to);

}  // namespace graphstore::test

#endif
