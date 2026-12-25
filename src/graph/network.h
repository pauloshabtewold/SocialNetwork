#ifndef NETWORK_H
#define NETWORK_H

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include <algorithm>
#include "user.h"
#include <queue>
#include "post.h"
#include "incomingPost.h"

namespace graphstore::detail {
struct PostRecord;
}

class Network {
public:
    // Default constructor
    // pre: none
    // post: creates a Network object with default values
    Network();

    // Network owns every User through unique_ptr, so a copy would have to
    // deep-copy all users and posts; copying is disabled and a move hands the
    // users over.
    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;
    Network(Network&&) = default;
    Network& operator=(Network&&) = default;
    ~Network() = default;

    // pre: fname is a valid filename
    // post: appends the users in the file and returns 0, or returns -1 when the
    //       file cannot be read or a record is rejected. A record whose id is
    //       not its position in the network stops the load; a friend id naming
    //       no loaded user is dropped. Each rejection writes one
    //       "<file>:<line>: ..." line to diag.
    int readUsers(const char* fname, std::ostream& diag = std::cerr);

    // pre: fname is a valid filename
    // post: writes the information into the file
    int writeUsers(const char* fname);

    // pre: user is not null
    // post: the network owns the User
    void addUser(std::unique_ptr<User> user);

    // pre: s1 and s2 are valid names
    // post: creates a connection between the two Users
    int addConnection(std::string s1, std::string s2);

    // pre: s1 and s2 are valid names
    // post: removes a connection between the two Users
    int removeConnection(std::string s1, std::string s2);

    // pre: name is a valid name
    // post: returns the corresponding ID for the User, or -1 if not found
    std::size_t getId(std::string name);

    // pre: none
    // post: returns the number of Users in the Network
    std::size_t numUsers();

    // pre: id is a valid ID
    // post: returns a non-owning pointer to the corresponding User, or nullptr
    //       if not found; valid while the Network lives and is not reloaded
    User* getUser(std::size_t id);
    
    // pre: from and to are valid IDs
    // post: returns a vector containing the shortest path of IDs
    std::vector<std::size_t> shortestPath(std::size_t from, std::size_t to);

    // pre: from and to are valid ids within the network
    // pre: distance is a non-negative integer
    // post: if a user is found at the distance, then to is set to the found id
    // post: if no user is found at the distance, then to is set to -1
    std::vector<std::size_t> distanceUser(std::size_t from, std::size_t& to, std::size_t distance);

    // pre: who is a valid id
    // post: returns a vector containing the ids of users who have the highest score and sets the score to the maximum score found
    std::vector<std::size_t> suggestFriends(std::size_t who, std::size_t& score);

    // pre: the network is initialized with users and friend connections
    // post: returns a vector of vectors where each vector represents a disjoint set of users
    std::vector<std::vector<std::size_t>> groups();

    // pre: fname is a valid filename
    // post: stores the posts in the file and returns 0, or returns -1 when the
    //       file cannot be read or a post was dropped. A post whose owner id or
    //       author name matches no user is dropped with one
    //       "<file>:<line>: ..." line written to diag.
    int readPosts(const char* fname, std::ostream& diag = std::cerr);

    // pre: ownerId is a valid ID, incoming is a boolean that specifies whether the post is incoming or not, author is a valid ID, and isPublic is a boolean that specifies whether the post is public or not
    // post: adds a new user post with the next free post id; adds nothing when
    //       the owner, or the author of an incoming post, is unknown
    void addPost(std::size_t ownerId, std::string message, std::size_t likes, bool incoming, std::size_t author, bool isPublic);

    // pre: name is a valid name, howMany is a positive integer, showOnlyPublic is a boolean
    // post: returns non-owning pointers to the first howMany posts in load
    //       order, or an empty vector when no user has the name; showOnlyPublic
    //       is accepted but not applied
    std::vector<Post*> displayPosts(std::string name, std::size_t howMany, bool showOnlyPublic);

    // post: reseeds reaction generation; the same seed and call order give
    //       the same reactions
    void setRandomSeed(std::uint32_t seed);

private:
    std::vector<std::unique_ptr<User>> users_;

    // Reactions are drawn from a generator owned by the Network: seeding it
    // per post from the clock repeats values within one second.
    std::mt19937 rng_;

    // One above the largest post id held so far, so addPost never reuses an id.
    std::size_t nextPostId_ = 0;

    // post: removes friend ids >= numUsers() from users firstId and later,
    //       writes one diag line per removed id and returns how many were
    //       removed; friendLines[i] is the file line of user firstId + i
    std::size_t dropUnknownFriends(const char* fname, std::size_t firstId,
                                   const std::vector<std::size_t>& friendLines, std::ostream& diag);

    // post: adds the parsed post to its owner (and a plain copy to the author
    //       of an incoming post) and returns true, or writes one diag line and
    //       returns false when the owner or author is unknown
    bool storeLoadedPost(const graphstore::detail::PostRecord& record, const char* fname,
                         std::ostream& diag);

    // post: reactor ids for one new post; every id names an existing user
    Post::Reactions randomReactions();
    std::vector<std::size_t> randomReactorIds();

    // pre: from and 'visited are valid vectors with sizes equal to the number of users in the network, id_ is a valid user ID within the network
    // post: performs a depth-first search (DFS) starting from the user with ID currentId
    std::vector<std::size_t> dfs(std::size_t userId, std::vector<bool>& visited);
};

#endif // NETWORK_H
